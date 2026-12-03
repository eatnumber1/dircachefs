// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// lane_sandbox_launcher [flags] -- COMMAND [ARGS...]
// Runs COMMAND in one lane's sandbox (lane_sandbox.h): the process becomes
// bubblewrap, so its exit status is the command's and killing it kills
// everything inside. Exit codes: the command's (128+N for signal N); 1 abseil
// refused the flags (a bad --flagfile among them); 2 usage; 125 refused or
// failed to start; on 1, 2 and 125 the command has not run. The flags may come
// from a file, one per line, by abseil's --flagfile=FILE (absl/flags/parse.cc,
// ReadFromFlagfile; lane_sandbox_launcher_test, AFlagsFileGivesTheFlags...).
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
ABSL_FLAG(std::vector<std::string>, ro_dirs, {},
          "comma-separated directories bound read-only after HOME's tmpfs and "
          "before the lane; none by default, no checkout is inferred.");
ABSL_FLAG(std::vector<std::string>, rw_dirs, {},
          "comma-separated directories bound read-write after the lane and "
          "credentials, before gate slots; none by default.");
ABSL_FLAG(std::string, home, "", "the home directory to hide; default: $HOME.");
ABSL_FLAG(std::string, bazel_cache, "",
          "the shared Bazel cache, read-write inside; default: "
          "HOME/.cache/bazel.");
ABSL_FLAG(std::string, disk_cache, "",
          "Bazel's disk cache (build --disk_cache in .bazelrc), read-write "
          "inside at its own "
          "path; default: HOME/.cache/bazel-disk-cache, bound only if it "
          "exists (it is performance only). A directory named here that is "
          "not there is refused.");
ABSL_FLAG(std::string, bazelisk_cache, "",
          "the bazelisk download, READ-ONLY inside at its own path; default: "
          "HOME/.cache/bazelisk, bound only if it exists. A directory named "
          "here that is not there is refused.");
ABSL_FLAG(std::string, gate_slots, "",
          "the host's Bazel-gate slots directory (tools/agents/"
          "bazel_gate.py), read-write inside at its own path, so a gate in "
          "the lane counts slots with the host's; default: the gate's own "
          "directory (kHostGateSlots, lane_sandbox.h). The launcher refuses "
          "to start a lane when it is not there; there is no way to turn "
          "that off.");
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
ABSL_FLAG(std::string, spool_root, "",
          "the merge spool root; default: HOME/.cache/dcfs/merge-spool; any "
          "rw_dir that equals, holds or lies in it is refused.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

constexpr std::string_view kUsage =
    "lane_sandbox_launcher --lane=DIR [flags] -- COMMAND [ARGS...]: runs "
    "COMMAND in the sandbox of one lane. --flagfile=FILE reads flags from "
    "FILE, one per line.";
constexpr int kUsageExit = 2;
constexpr int kRefusedExit = 125;

// Whether the gate slots directory is there; if it is not, says so on stderr.
// A lane started without it has a /tmp of its own, so its Bazel gate counts
// slots apart from the host's and grants more than the host can run, and
// nothing says so (F309, the model's private_gate_slots). A check that did not
// run gives no answer (docs/rules/process/fail-no-answer.md), so the launcher
// gives none: it starts no lane, and has no flag that says otherwise.
bool HasGateSlots(const dcfs::lane_sandbox::Config &config) {
  if (!dcfs::lane_sandbox::DirectoryIfPresent(config.gate_slots).empty()) {
    return true;
  }
  absl::FPrintF(stderr,
                "lane_sandbox_launcher: refused: --gate_slots '%s' is not a "
                "directory that exists at a clean absolute path, and without "
                "it the lane's Bazel gate would count slots apart from the "
                "host's (F309); make it or name another with --gate_slots "
                "(docs/rules/process/fail-no-answer.md)\n",
                config.gate_slots);
  return false;
}

// Sets default values for configuration options that were not explicitly set.
void PopulateConfigDefaults(dcfs::lane_sandbox::Config &config,
                            std::string_view argv0) {
  config.lane = absl::GetFlag(FLAGS_lane);
  config.ro_dirs = absl::GetFlag(FLAGS_ro_dirs);
  config.rw_dirs = absl::GetFlag(FLAGS_rw_dirs);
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
  // The disk cache and the download are bound when they are there and not
  // otherwise (neither is an interference hazard: a lane without the cache is
  // slower, and the download is only read); one a flag names is bound or
  // refused. The gate slots have a default that is always checked, below.
  config.disk_cache = absl::GetFlag(FLAGS_disk_cache);
  if (config.disk_cache.empty()) {
    config.disk_cache = dcfs::lane_sandbox::DirectoryIfPresent(
        absl::StrCat(config.home, "/.cache/bazel-disk-cache"));
  }
  config.bazelisk_cache = absl::GetFlag(FLAGS_bazelisk_cache);
  if (config.bazelisk_cache.empty()) {
    config.bazelisk_cache = dcfs::lane_sandbox::DirectoryIfPresent(
        absl::StrCat(config.home, "/.cache/bazelisk"));
  }
  config.gate_slots = absl::GetFlag(FLAGS_gate_slots);
  if (config.gate_slots.empty()) {
    config.gate_slots = std::string(dcfs::lane_sandbox::kHostGateSlots);
  }
  config.bwrap = absl::GetFlag(FLAGS_bwrap);
  if (config.bwrap.empty()) {
    config.bwrap = dcfs::lane_sandbox::PinnedBwrap(std::string(argv0));
  }
  config.credential_files = absl::GetFlag(FLAGS_credential_files);
  config.devices = absl::GetFlag(FLAGS_devices);
  config.pass_environment = absl::GetFlag(FLAGS_pass_env);
  config.spool_root = absl::GetFlag(FLAGS_spool_root);
  if (config.spool_root.empty()) {
    config.spool_root = absl::StrCat(config.home, "/.cache/dcfs/merge-spool");
  }
}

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
  PopulateConfigDefaults(config, argv[0]);

  if (config.lane.empty() || rest.size() < 2) {
    absl::FPrintF(stderr, "%s\n", kUsage);
    return kUsageExit;
  }
  // After the usage check, so that a missing flag is still a usage error.
  if (!HasGateSlots(config)) return kRefusedExit;
  std::vector<std::string> command(rest.begin() + 1, rest.end());
  // Returns only on failure: the command has not run, and is not run any
  // other way.
  absl::Status status = dcfs::lane_sandbox::Exec(config, command);
  absl::FPrintF(stderr, "lane_sandbox_launcher: refused: %s\n",
                status.ToString());
  return kRefusedExit;
}
