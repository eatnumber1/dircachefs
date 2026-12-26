// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/scoped_check.h"

#include <sys/stat.h>

// WIFEXITED and WEXITSTATUS: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header.
#include <stdlib.h>

#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"

namespace dcfs {
namespace {

// The C++ rules among the targets of EXPRESSION.
constexpr std::string_view kCxxRules =
    R"(kind("cc_(library|binary|test) rule", EXPRESSION))";

bool IsFile(const std::string &path) {
  absl::StatusOr<struct stat> found = syscalls::stat(path);
  return found.ok() && S_ISREG(found->st_mode);
}

// `package/name`, or `name` in the root package.
std::string Joined(std::string_view package, std::string_view name) {
  return package.empty() ? std::string(name) : absl::StrCat(package, "/", name);
}

// The path below the workspace of `//pkg:file`; none for another repository's.
std::optional<std::string> LabelPath(std::string_view label) {
  if (!absl::ConsumePrefix(&label, "//")) {
    return std::nullopt;
  }
  std::pair<std::string_view, std::string_view> parts =
      absl::StrSplit(label, absl::MaxSplits(':', 1));
  return Joined(parts.first, parts.second);
}

// `//pkg:file` for the file `path`: pkg is the nearest directory above it that
// has a BUILD file.
absl::StatusOr<std::string> FileLabel(std::string_view workspace,
                                      std::string_view path) {
  std::string_view package = path;
  while (!package.empty()) {
    size_t slash = package.rfind('/');
    package = package.substr(0, slash == std::string_view::npos ? 0 : slash);
    std::string build = absl::StrCat(workspace, "/", Joined(package, "BUILD"));
    if (IsFile(absl::StrCat(build, ".bazel")) || IsFile(build)) {
      std::string_view name = path.substr(package.size());
      absl::ConsumePrefix(&name, "/");
      return absl::StrCat("//", package, ":", name);
    }
  }
  return InvalidArgumentErrorBuilder() << path << ": no BUILD file above it";
}

// The first by name of the C++ targets among those of `expression`. A file
// that several targets list (a test built with fault injection variants) has
// the same findings from each.
absl::StatusOr<std::string> CxxTarget(std::string_view expression,
                                      LabelQuery query) {
  ASSIGN_OR_RETURN(
      std::vector<std::string> targets,
      query(absl::StrReplaceAll(kCxxRules, {{"EXPRESSION", expression}})));
  if (targets.empty()) {
    return NotFoundErrorBuilder() << "no C++ target";
  }
  return *absl::c_min_element(targets);
}

// The files of the attribute `attribute` of `target` that end in one of
// `suffixes`.
absl::StatusOr<std::vector<std::string>> ListedFiles(std::string_view attribute,
                                                     std::string_view target,
                                                     LabelQuery query) {
  ASSIGN_OR_RETURN(
      std::vector<std::string> labels,
      query(absl::StrCat("labels(", attribute, ", ", target, ")")));
  std::vector<std::string> paths;
  for (std::string_view label : labels) {
    std::optional<std::string> path = LabelPath(label);
    if (path.has_value() && (path->ends_with(".cc") || path->ends_with(".h"))) {
      paths.push_back(*std::move(path));
    }
  }
  return paths;
}

// The files of a target.
struct TargetFiles {
  std::vector<std::string> all;
  // Those the aspect analyses: its .cc sources, or its headers if it has none.
  std::vector<std::string> units;
};

absl::StatusOr<TargetFiles> FilesOf(std::string_view target, LabelQuery query) {
  ASSIGN_OR_RETURN(std::vector<std::string> sources,
                   ListedFiles("srcs", target, query));
  ASSIGN_OR_RETURN(std::vector<std::string> headers,
                   ListedFiles("hdrs", target, query));
  TargetFiles files;
  absl::c_copy_if(sources, std::back_inserter(files.units),
                  [](std::string_view path) { return path.ends_with(".cc"); });
  if (files.units.empty()) {
    absl::c_copy_if(headers, std::back_inserter(files.units),
                    [](std::string_view path) { return path.ends_with(".h"); });
  }
  files.all = std::move(sources);
  absl::c_move(headers, std::back_inserter(files.all));
  return files;
}

// Adds the units and the scope of one target or file to a plan.
class Planner {
 public:
  Planner(std::string_view workspace, LabelQuery query)
      : workspace_(workspace), query_(query) {}

  absl::Status AddTarget(std::string_view label) {
    ASSIGN_OR_RETURN(std::string target, CxxTarget(label, query_),
                     _ << label << ": no C++ target of that name");
    ASSIGN_OR_RETURN(TargetFiles files, FilesOf(target, query_));
    Add(target, files.units);
    plan_.scope.insert(files.all.begin(), files.all.end());
    return absl::OkStatus();
  }

  absl::Status AddFile(const std::string &path) {
    if (!IsFile(absl::StrCat(workspace_, "/", path))) {
      return NotFoundErrorBuilder() << path << ": not a file in the workspace";
    }
    ASSIGN_OR_RETURN(std::string label, FileLabel(workspace_, path));
    ASSIGN_OR_RETURN(
        std::string target,
        CxxTarget(absl::StrCat("same_pkg_direct_rdeps(", label, ")"), query_),
        _ << path << ": no C++ target lists it in srcs or hdrs");
    ASSIGN_OR_RETURN(TargetFiles files, FilesOf(target, query_));
    if (absl::c_linear_search(files.units, path)) {
      files.units = {path};
    }
    Add(target, files.units);
    plan_.scope.insert(path);
    return absl::OkStatus();
  }

  CheckPlan Plan() && { return std::move(plan_); }

 private:
  void Add(const std::string &target, std::span<const std::string> paths) {
    if (!absl::c_linear_search(plan_.targets, target)) {
      plan_.targets.push_back(target);
    }
    for (const std::string &path : paths) {
      TranslationUnit unit{.target = target, .path = path};
      if (!absl::c_linear_search(plan_.units, unit)) {
        plan_.units.push_back(std::move(unit));
      }
    }
  }

  std::string_view workspace_;
  LabelQuery query_;
  CheckPlan plan_;
};

}  // namespace

absl::StatusOr<CheckPlan> PlanCheck(std::span<const std::string> args,
                                    std::string_view workspace,
                                    LabelQuery query) {
  if (args.empty()) {
    return InvalidArgumentErrorBuilder()
           << "usage: style_check FILE_OR_TARGET...";
  }
  Planner planner(workspace, query);
  for (const std::string &arg : args) {
    RETURN_IF_ERROR(arg.starts_with("//") ? planner.AddTarget(arg)
                                          : planner.AddFile(arg));
  }
  return std::move(planner).Plan();
}

std::vector<std::string> BuildArguments(const CheckPlan &plan) {
  std::vector<std::string> args = {
      "build",
      // .bazelrc would leave what this tool reads on BuildBuddy.
      "--remote_download_outputs=toplevel",
      "--aspects=//tools:style_checks.bzl%style_aspect",
      "--aspects_parameters=tidy=yes",
      absl::StrCat("--output_groups=",
                   absl::StrJoin(plan.units, ",",
                                 [](std::string *absl_nonnull out,
                                    const TranslationUnit &unit) {
                                   absl::StrAppend(out, "style_tu@", unit.path);
                                 }))};
  absl::c_copy(plan.targets, std::back_inserter(args));
  return args;
}

std::vector<std::string> TidyOutputs(std::string_view bin_directory,
                                     std::span<const TranslationUnit> units) {
  std::vector<std::string> outputs;
  for (const TranslationUnit &unit : units) {
    std::string target = absl::StrReplaceAll(
        absl::StripPrefix(unit.target, "//"), {{":", "/_style/"}});
    outputs.push_back(absl::StrCat(bin_directory,
                                   target.starts_with('/') ? "" : "/", target,
                                   "/", unit.path, ".tidy.txt"));
  }
  return outputs;
}

std::vector<std::string> GateCommand(std::string_view python,
                                     std::string_view workspace) {
  return {std::string(python), "-I",
          absl::StrCat(workspace, "/tools/agents/bazel_gate.py")};
}

absl::StatusOr<std::string> RunBazel(std::span<const std::string> gate,
                                     std::string_view workspace,
                                     std::span<const std::string> args,
                                     Capture capture) {
  std::vector<std::string> argv(gate.begin(), gate.end());
  argv.emplace_back("bazel");
  absl::c_copy(args, std::back_inserter(argv));
  ASSIGN_OR_RETURN(ProgramRun run, RunProgram(argv.front(), argv, capture,
                                              {.directory = workspace}));
  if (!WIFEXITED(run.wait_status) || WEXITSTATUS(run.wait_status) != 0) {
    return InternalErrorBuilder()
           << absl::StrJoin(argv, " ") << ": ended with wait status "
           << run.wait_status;
  }
  return std::move(run.output);
}

}  // namespace dcfs
