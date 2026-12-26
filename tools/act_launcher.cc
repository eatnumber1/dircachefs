// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/act_launcher.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace dcfs {

absl::StatusOr<ActFiles> ParseActFiles(std::string_view text) {
  absl::btree_map<std::string_view, std::string_view> values;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    std::pair<std::string_view, std::string_view> option =
        absl::StrSplit(line, absl::MaxSplits('=', 1));
    if (!values.insert(option).second) {
      return InvalidArgumentErrorBuilder() << "repeated key: " << option.first;
    }
  }
  for (std::string_view key : {"act", "image_file"}) {
    if (values[key].empty()) {
      return InvalidArgumentErrorBuilder() << "missing key: " << key;
    }
  }
  return ActFiles{.act = std::string(values["act"]),
                  .image_file = std::string(values["image_file"])};
}

absl::StatusOr<std::string> PathInManifest(std::string_view manifest,
                                           std::string_view name) {
  for (std::string_view line : absl::StrSplit(manifest, '\n')) {
    std::pair<std::string_view, std::string_view> file =
        absl::StrSplit(line, absl::MaxSplits(' ', 1));
    if (file.first == name && !file.second.empty()) {
      return std::string(file.second);
    }
  }
  return NotFoundErrorBuilder() << name << " is not in the runfiles manifest";
}

std::string ActContainerOptions(const ActSettings &settings) {
  std::string options =
      absl::StrCat("--label dcfs.owner=act --memory ", settings.memory);
  if (!settings.repository_cache.empty()) {
    absl::StrAppend(&options, " -v ", settings.repository_cache,
                    ":/root/.cache/bazel/_bazel_root/cache/repos:ro");
  }
  if (settings.kvm_group.has_value()) {
    absl::StrAppend(&options, " --device /dev/kvm --group-add ",
                    *settings.kvm_group);
  }
  return options;
}

std::string_view ActKvmNote(const ActSettings &settings) {
  return settings.kvm_group.has_value()
             ? ""
             : "act: no /dev/kvm for the job container (none on this host, or "
               "DCFS_ACT_NO_KVM set); it will use TCG\n";
}

std::vector<std::string> ActArgv(const ActSettings &settings,
                                 std::span<const std::string> args) {
  std::vector<std::string> argv = {
      settings.act,
      "--platform",
      absl::StrCat("ubuntu-latest=", settings.image),
      "--platform",
      absl::StrCat("ubuntu-24.04=", settings.image),
      "--container-architecture",
      "linux/amd64",
      "--container-options",
      ActContainerOptions(settings),
      "--pull=false",
      "--rm",
      "--action-cache-path",
      absl::StrCat(settings.state, "/actions"),
      "--cache-server-path",
      absl::StrCat(settings.state, "/cache"),
      "--artifact-server-path",
      absl::StrCat(settings.state, "/artifacts"),
      "--workflows",
      ".github/workflows/ci.yml"};
  if (settings.ci_bazelrc) {
    // act reads the value from its own environment.
    argv.insert(argv.end(), {"--env", "DCFS_CI_BAZELRC"});
  }
  argv.insert(argv.end(), args.begin(), args.end());
  return argv;
}

std::optional<gid_t> DeviceGroup(std::string_view path) {
  absl::StatusOr<struct stat> st = syscalls::stat(path);
  if (!st.ok() || !S_ISCHR(st->st_mode)) return std::nullopt;
  return st->st_gid;
}

}  // namespace dcfs
