// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// nektos/act with this repository's settings (third_party/act/README.md):
// the commands tools/act_launcher_main.cc runs.
#ifndef DCFS_TOOLS_ACT_LAUNCHER_H_
#define DCFS_TOOLS_ACT_LAUNCHER_H_

#include <sys/types.h>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// The runfiles //third_party/act names, as their manifest does: `key=value`
// lines, each key once.
struct ActFiles {
  std::string act = {};
  // The file that holds the runner image's name, pinned by digest.
  std::string image_file = {};
};
absl::StatusOr<ActFiles> ParseActFiles(std::string_view text);

// Where the file `name` is by the text of a runfiles manifest, whose lines are
// `name path`.
absl::StatusOr<std::string> PathInManifest(std::string_view manifest,
                                           std::string_view name);

struct ActSettings {
  std::string act = {};
  std::string image = {};
  // Where act keeps its downloaded actions, its cache and its artifacts.
  std::string state = {};
  // The job container's memory limit, as docker takes it: an out-of-memory
  // kill stays inside the container (a global one on a shared machine picks
  // the biggest process of anyone).
  std::string memory = {};
  // The host's Bazel repository cache, which a job reads and cannot write, or
  // empty.
  std::string repository_cache = {};
  // The group that may open /dev/kvm, or nothing if a job does not get it.
  std::optional<gid_t> kvm_group = std::nullopt;
  // Whether a job gets this process's DCFS_CI_BAZELRC.
  bool ci_bazelrc = false;
};

// The options of docker for a job's container. The label is what tells our
// containers from everyone else's on this machine.
std::string ActContainerOptions(const ActSettings &settings);

// What to say of a job that gets no /dev/kvm: a line, or nothing if it does.
std::string_view ActKvmNote(const ActSettings &settings);

// act's command, with `args` last.
std::vector<std::string> ActArgv(const ActSettings &settings,
                                 std::span<const std::string> args);

// The group of the character device at `path`, or nothing if there is none.
std::optional<gid_t> DeviceGroup(std::string_view path);

}  // namespace dcfs

#endif  // DCFS_TOOLS_ACT_LAUNCHER_H_
