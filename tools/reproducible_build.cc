// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/reproducible_build.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "tools/ci_test_driver.h"
#include "tools/directories.h"
#include "tools/repro_compare.h"
#include "tools/text_files.h"

namespace dcfs {
namespace {

constexpr std::string_view kTarget = "//tools/release:bundle";
constexpr std::string_view kTargetPath = "bazel-bin/tools/release/bundle";

// The two builds.
constexpr std::string_view kBuilds[] = {"a", "b"};

class Builder {
 public:
  Builder(const ReproducibleBuild &build, std::string directory, CiHost &host)
      : build_(build), directory_(std::move(directory)), host_(host) {}

  // Builds `name` unless an earlier run left its output.
  absl::Status Build(std::string_view name) {
    ASSIGN_OR_RETURN(std::vector<std::string> left, ListNames(Output(name)));
    if (!left.empty()) return absl::OkStatus();
    RETURN_IF_ERROR(CopyCheckout(name));
    std::vector<std::string> command = {
        "build",
        // A machine whose own rc makes remote the default would otherwise
        // serve both builds from one remote cache, and the comparison would
        // prove nothing.
        "--config=local", "--disk_cache="};
    // The second build also has a repository contents cache of its own: a path
    // or time that leaked into an extracted repository of the shared cache
    // would then differ between the two (it costs a second extraction of
    // every repository, LLVM's 1.9 GB included).
    if (name == kBuilds[1]) {
      command.emplace_back(
          absl::StrCat("--repo_contents_cache=", directory_, "/contents_b"));
    }
    if (!build_.profile.empty()) {
      std::string profile = CiProfileNamed(build_.profile, name);
      RETURN_IF_ERROR(
          host_.MakeDirectories(profile.substr(0, profile.rfind('/'))));
      command.emplace_back(absl::StrCat("--profile=", profile));
    }
    command.insert(command.end(), build_.flags.begin(), build_.flags.end());
    command.emplace_back(kTarget);
    RETURN_IF_ERROR(Run(Bazel(name, command)));
    // Bazel's output stays in the output base; the copy is what an interrupted
    // or a kept run is known by.
    return Run({"cp", "-r", "--no-preserve=mode",
                absl::StrCat(Copy(name), "/", kTargetPath), Output(name)});
  }

  // What differs between the two outputs, or nothing.
  absl::StatusOr<std::string> Differences() {
    absl::btree_set<std::string> files;
    for (std::string_view name : kBuilds) {
      ASSIGN_OR_RETURN(std::vector<std::string> names, ListNames(Output(name)));
      files.insert(names.begin(), names.end());
    }
    if (files.empty()) {
      return FailedPreconditionErrorBuilder() << "the bundle has no file";
    }
    std::string differences;
    for (const std::string &file : files) {
      std::string first = absl::StrCat(Output(kBuilds[0]), "/", file);
      std::string second = absl::StrCat(Output(kBuilds[1]), "/", file);
      ASSIGN_OR_RETURN(std::string first_bytes, host_.ReadFile(first));
      ASSIGN_OR_RETURN(std::string second_bytes, host_.ReadFile(second));
      std::optional<std::string> difference =
          BuildDifference({.path = first, .bytes = first_bytes},
                          {.path = second, .bytes = second_bytes});
      if (difference.has_value()) absl::StrAppend(&differences, *difference);
    }
    return differences;
  }

  // Stops the two Bazel servers, those that were started.
  void StopServers() {
    for (std::string_view name : kBuilds) {
      if (NamesOrNote(OutputBase(name)).empty()) continue;
      Note(host_.Run(Bazel(name, {"shutdown", "--config=local"}), true)
               .status());
    }
  }

  void Remove() {
    for (std::string_view name : kBuilds) {
      // Bazel makes a directory output, as the bundle, read-only.
      std::string outputs =
          absl::StrCat(OutputBase(name), "/execroot/_main/bazel-out");
      if (NamesOrNote(outputs).empty()) continue;
      Note(Run({"find", outputs, "-type", "d", "!", "-perm", "-u+w", "-exec",
                "chmod", "u+w", "{}", "+"}));
    }
    Note(Run({"rm", "-rf", directory_}));
  }

 private:
  std::string Copy(std::string_view name) const {
    return absl::StrCat(directory_, "/src_", name);
  }
  std::string OutputBase(std::string_view name) const {
    return absl::StrCat(directory_, "/ob_", name);
  }
  std::string Output(std::string_view name) const {
    return absl::StrCat(directory_, "/out_", name);
  }

  // Bazel's `command` in the copy `name`, started by the checkout's own script.
  std::vector<std::string> Bazel(std::string_view name,
                                 const std::vector<std::string> &command) {
    std::vector<std::string> argv = {
        "env", absl::StrCat("--chdir=", Copy(name)),
        absl::StrCat(build_.workspace, "/tools/bazel"),
        absl::StrCat("--output_base=", OutputBase(name))};
    argv.insert(argv.end(), command.begin(), command.end());
    return argv;
  }

  absl::Status Run(const std::vector<std::string> &argv) {
    ASSIGN_OR_RETURN(CiProcessResult ran, host_.Run(argv, false));
    if (ran.exit_code == 0) return absl::OkStatus();
    return InternalErrorBuilder()
           << absl::StrJoin(argv, " ") << " ended with " << ran.exit_code;
  }

  // The tracked and the untracked files of the checkout, but not the ignored
  // ones, and its bazelrc, which has CI's cache settings.
  absl::Status CopyCheckout(std::string_view name) {
    RETURN_IF_ERROR(host_.MakeDirectories(Copy(name)));
    ASSIGN_OR_RETURN(
        CiProcessResult listed,
        host_.Run(
            std::vector<std::string>{"git", "-C", build_.workspace, "ls-files",
                                     "-co", "--exclude-standard", "-z"},
            true));
    if (listed.exit_code != 0) {
      return InternalErrorBuilder()
             << "git ls-files ended with " << listed.exit_code;
    }
    std::string list = absl::StrCat(directory_, "/files");
    std::string archive = absl::StrCat(directory_, "/files.tar");
    RETURN_IF_ERROR(host_.WriteFile(list, listed.output, OldText::kReplaced));
    RETURN_IF_ERROR(Run(
        {"tar", "-C", build_.workspace, "--null", "-T", list, "-cf", archive}));
    RETURN_IF_ERROR(Run({"tar", "-C", Copy(name), "-xf", archive}));
    host_.RemoveFile(archive);
    absl::StatusOr<std::string> settings =
        host_.ReadFile(absl::StrCat(build_.workspace, "/user.bazelrc"));
    if (absl::IsNotFound(settings.status())) return absl::OkStatus();
    RETURN_IF_ERROR(settings.status());
    return host_.WriteFile(absl::StrCat(Copy(name), "/user.bazelrc"), *settings,
                           OldText::kReplaced);
  }

  // The names in `directory`; none, and a note, where it cannot be read.
  std::vector<std::string> NamesOrNote(const std::string &directory) {
    absl::StatusOr<std::vector<std::string>> names = ListNames(directory);
    if (names.ok()) return *std::move(names);
    Note(names.status());
    return {};
  }

  // What goes wrong after the verdict changes nothing in it.
  void Note(const absl::Status &status) {
    if (status.ok()) return;
    host_.Err(absl::StrCat("reproducible_build: ", status, "\n"));
  }

  const ReproducibleBuild &build_;
  std::string directory_;
  CiHost &host_;
};

absl::StatusOr<std::string> BuildBoth(Builder &builder) {
  for (std::string_view name : kBuilds) RETURN_IF_ERROR(builder.Build(name));
  return builder.Differences();
}

// What differs between two builds of the bundle, or nothing.
absl::StatusOr<std::string> BuildAndCompare(const ReproducibleBuild &build,
                                            CiHost &host) {
  std::string directory = build.kept;
  if (directory.empty()) {
    ASSIGN_OR_RETURN(directory, syscalls::mkdtemp(absl::StrCat(
                                    build.temporary, "/dcfs-repro.XXXXXX")));
  }
  Builder builder(build, directory, host);
  absl::StatusOr<std::string> differences = BuildBoth(builder);
  builder.StopServers();
  if (build.kept.empty()) builder.Remove();
  return differences;
}

}  // namespace

int BuildReproducibly(const ReproducibleBuild &build, CiHost &host) {
  absl::StatusOr<std::string> differences = BuildAndCompare(build, host);
  if (!differences.ok()) {
    host.Err(absl::StrCat("reproducible_build: ", differences.status(), "\n"));
    return 1;
  }
  host.Err(*differences);
  if (!differences->empty()) return 1;
  host.Out(kReproducible);
  return 0;
}

}  // namespace dcfs
