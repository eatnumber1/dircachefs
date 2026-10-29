// SPDX-License-Identifier: MIT
// lane_sandbox_launcher [flags] -- COMMAND [ARGS...]
// Runs COMMAND in one lane's sandbox (lane_sandbox.h): the process becomes
// bubblewrap, so its exit status is the command's and killing it kills
// everything inside. Exit codes: the command's (128+N for signal N); 2 usage;
// 125 refused or failed to start, with the command not run.
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "tools/agents/lane_sandbox.h"
#include "tools/agents/lane_sandbox_pinned.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units.
ABSL_FLAG(std::string, bwrap, "",
          "bubblewrap's program; default: the pinned Alpine bubblewrap-static "
          "of this launcher's runfiles.");
ABSL_FLAG(std::string, lane, "", "the lane's checkout, read-write inside.");
ABSL_FLAG(std::string, rootfs, "",
          "the lane root filesystem, an extracted directory (see "
          "lane_rootfs_extract): its /usr, root-level directories and /etc "
          "are shown instead of the host's; default: the host's /usr.");
ABSL_FLAG(std::string, home, "", "the home directory to hide; default: $HOME.");
ABSL_FLAG(std::string, bazel_cache, "",
          "the shared Bazel cache, read-write inside; default: "
          "HOME/.cache/bazel.");
ABSL_FLAG(std::vector<std::string>, credential_files, {},
          "comma-separated files below HOME bound read-only inside; none by "
          "default.");
ABSL_FLAG(std::vector<std::string>, devices, {},
          "comma-separated character devices below /dev bound read-write "
          "inside, besides bubblewrap's minimal /dev; none by default.");
ABSL_FLAG(std::vector<std::string>, pass_env, {},
          "comma-separated names of environment variables to pass in, besides "
          "HOME and PATH. The values appear in bubblewrap's argv, so they are "
          "not secret; use --credential_files for a credential.");
ABSL_FLAG(std::optional<int>, json_status_fd, std::nullopt,
          "an inherited file descriptor (3 or more) that bubblewrap writes "
          "its JSON status to: a child-pid object once the sandbox is being "
          "set up and an exit-code object when the command exits; a stream "
          "without exit-code is a sandbox that failed to set up.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

constexpr std::string_view kUsage =
    "lane_sandbox_launcher --lane=DIR [flags] -- COMMAND [ARGS...]: runs "
    "COMMAND in the sandbox of one lane.";
constexpr int kUsageExit = 2;
constexpr int kRefusedExit = 125;

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv, char **envp) {
  absl::SetProgramUsageMessage(kUsage);
  // The program's name, then the arguments the flags left.
  std::vector<std::string> rest;
  for (std::string_view arg : absl::ParseCommandLine(argc, argv)) {
    rest.emplace_back(arg);
  }

  dcfs::lane_sandbox::Config config;
  for (size_t i = 0; envp[i] != nullptr; ++i) {
    std::string_view text = envp[i];
    size_t equals = text.find('=');
    if (equals == std::string_view::npos) continue;
    config.host_environment.emplace(text.substr(0, equals),
                                    text.substr(equals + 1));
  }
  config.lane = absl::GetFlag(FLAGS_lane);
  config.rootfs = absl::GetFlag(FLAGS_rootfs);
  config.json_status_fd = absl::GetFlag(FLAGS_json_status_fd);
  config.home = absl::GetFlag(FLAGS_home);
  if (config.home.empty()) {
    auto home = config.host_environment.find("HOME");
    if (home != config.host_environment.end()) config.home = home->second;
  }
  config.bazel_cache = absl::GetFlag(FLAGS_bazel_cache);
  if (config.bazel_cache.empty()) {
    config.bazel_cache = absl::StrCat(config.home, "/.cache/bazel");
  }
  config.bwrap = absl::GetFlag(FLAGS_bwrap);
  if (config.bwrap.empty()) {
    config.bwrap = dcfs::lane_sandbox::PinnedBwrap(argv[0]);
  }
  config.credential_files = absl::GetFlag(FLAGS_credential_files);
  config.devices = absl::GetFlag(FLAGS_devices);
  config.pass_environment = absl::GetFlag(FLAGS_pass_env);

  if (config.lane.empty() || rest.size() < 2) {
    absl::FPrintF(stderr, "%s\n", kUsage);
    return kUsageExit;
  }
  std::vector<std::string> command(rest.begin() + 1, rest.end());
  // Returns only on failure: the command has not run, and is not run any
  // other way.
  absl::Status status = dcfs::lane_sandbox::Exec(config, command);
  absl::FPrintF(stderr, "lane_sandbox_launcher: refused: %s\n",
                status.ToString());
  return kRefusedExit;
}
