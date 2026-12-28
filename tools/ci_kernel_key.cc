// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_kernel_key.h"

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "simdjson.h"
#include "weakens/process_runner.h"

namespace dcfs {

KernelKeyHost::~KernelKeyHost() = default;

namespace {

// The hex digits of a SHA-256 digest.
constexpr size_t kDigestDigits = 64;

const std::vector<std::string> &BazelCommand() {
  static const absl::NoDestructor<std::vector<std::string>> kBazel(
      {"tools/bazel"});
  return *kBazel;
}
// The file that pins Bazel itself, hence the repository rules of its
// bazel_tools. MODULE.bazel and its lock are not hashed whole: a change to a
// dependency the kernels do not use would change the key and so rebuild them
// cold (46 to 60 minutes in two CI jobs). The definitions of the external
// repositories the kernels use are hashed instead (ExternalDefinitions).
constexpr std::string_view kNamedFiles[] = {".bazelversion"};
// What git lists beside them: the toolchain's definitions, which the LLVM
// repository's rule loads from this repository. The Debian locks are not
// listed: a lock reaches a repository's definition (a package's URL and
// digest, a set's lock_content), and the kernels' definitions are hashed.
const std::vector<std::string> &GitFilesCommand() {
  static const absl::NoDestructor<std::vector<std::string>> kGitFiles(
      {"git", "ls-files", "third_party/llvm"});
  return *kGitFiles;
}
// The labels of the repository itself; the source query's `filter` keeps these
// (the external repositories are pinned by their definitions).
constexpr std::string_view kMainRepository = "//";

// The argv of a Bazel command. `flags` are the build's own: `aquery` takes
// them (its action keys depend on the configuration), `query` does not (it
// refuses a config of the build, and what it lists does not depend on one).
std::vector<std::string> Bazel(std::string_view command,
                               std::span<const std::string> flags,
                               std::vector<std::string> options,
                               std::string expression) {
  std::vector<std::string> argv = BazelCommand();
  argv.emplace_back(command);
  argv.insert(argv.end(), flags.begin(), flags.end());
  argv.insert(argv.end(), options.begin(), options.end());
  argv.push_back(std::move(expression));
  return argv;
}

// The sorted action keys of `document`, the JSON that `bazel aquery
// --output=jsonproto` prints.
absl::StatusOr<std::vector<std::string>> ActionKeys(std::string_view document) {
  simdjson::dom::parser parser;
  simdjson::dom::element root;
  if (parser.parse(document.data(), document.size()).get(root) !=
      simdjson::SUCCESS) {
    return absl::InternalError("bazel aquery printed no JSON");
  }
  simdjson::dom::array actions;
  if (root.at_key("actions").get(actions) != simdjson::SUCCESS) {
    return absl::InternalError("bazel aquery printed no `actions`");
  }
  std::vector<std::string> keys;
  for (simdjson::dom::element action : actions) {
    std::string_view key;
    if (action.at_key("actionKey").get(key) != simdjson::SUCCESS) {
      return absl::InternalError("an action of bazel aquery has no actionKey");
    }
    keys.emplace_back(key);
  }
  if (keys.empty()) return absl::InternalError("bazel aquery lists no action");
  std::ranges::sort(keys);
  return keys;
}

// The path of a label of the main repository: `//a/b:c` is `a/b/c`, `//:c` is
// `c`.
std::string PathOf(std::string_view label) {
  std::string path(label.substr(kMainRepository.size()));
  if (absl::StartsWith(path, ":")) path.erase(0, 1);
  std::ranges::replace(path, ':', '/');
  return path;
}

// Whether `c` can be in the name of a repository (Bazel's canonical names
// have `+`, `~`, `.`, `-` and `_` beside letters and digits).
bool IsRepositoryNameCharacter(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) ||
         absl::StrContains("+~.-_", c);
}

// The repositories a label list names, as `@name` or `@@name` (the label's
// text up to its `//`), sorted, once each. The main repository (`//`, `@//`,
// `@@//`) is not one.
absl::btree_set<std::string> RepositoriesOfLabels(std::string_view labels) {
  absl::btree_set<std::string> repositories;
  for (std::string_view label : absl::StrSplit(labels, '\n')) {
    if (!absl::StartsWith(label, "@")) continue;
    size_t end = label.find("//");
    if (end == std::string_view::npos) continue;
    std::string_view name = label.substr(0, end);
    if (name.find_first_not_of('@') == std::string_view::npos) continue;
    repositories.emplace(name);
  }
  return repositories;
}

// The repositories `bazel mod show_repo` printed definitions mention as
// `@@name//`: the rules a repository rule loads, the repositories its
// attributes name. (Its own header, `## @@name:`, has no `//`.)
absl::btree_set<std::string> RepositoriesMentioned(
    std::string_view definitions) {
  absl::btree_set<std::string> repositories;
  for (size_t at = definitions.find("@@"); at != std::string_view::npos;
       at = definitions.find("@@", at + 2)) {
    size_t end = at + 2;
    while (end < definitions.size() &&
           IsRepositoryNameCharacter(definitions[end])) {
      ++end;
    }
    if (end == at + 2 || definitions.substr(end, 2) != "//") continue;
    repositories.emplace(definitions.substr(at, end - at));
  }
  return repositories;
}

// The definitions (`bazel mod show_repo`: the repository rule and its
// attributes, as resolved from MODULE.bazel, the lock and the extensions) of
// the external repositories in `labels`, and of every repository those
// definitions in turn mention, until no new one appears. A repository's
// contents are fixed by its definition (its URLs and digests), so the
// kernels' external inputs change the text exactly when they can change.
absl::StatusOr<std::string> ExternalDefinitions(KernelKeyHost &host,
                                                std::string_view labels) {
  absl::btree_set<std::string> pending = RepositoriesOfLabels(labels);
  if (pending.empty()) {
    return absl::InternalError("bazel query lists no external repository");
  }
  absl::btree_set<std::string> done;
  std::string definitions;
  while (!pending.empty()) {
    std::vector<std::string> argv = BazelCommand();
    argv.insert(argv.end(), {"mod", "show_repo"});
    argv.insert(argv.end(), pending.begin(), pending.end());
    ASSIGN_OR_RETURN(std::string printed, host.Stdout(argv));
    // Bazel's own install directory, which varies by machine and user; the
    // version it holds is .bazelversion's.
    for (std::string_view line :
         absl::StrSplit(printed, '\n', absl::SkipEmpty())) {
      if (absl::StrContains(line, "repo located at")) continue;
      absl::StrAppend(&definitions, line, "\n");
    }
    done.insert(pending.begin(), pending.end());
    absl::btree_set<std::string> next;
    for (const std::string &name : RepositoriesMentioned(printed)) {
      if (!done.contains(name)) next.insert(name);
    }
    pending = std::move(next);
  }
  return definitions;
}

absl::StatusOr<std::string> ReadFile(std::string_view workspace,
                                     std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(absl::StrCat(workspace, "/", path), 0));
  return ReadAll(fd);
}

// What `sha256sum PATH` prints: the digest of the file's contents, two
// spaces, the path, a newline.
absl::StatusOr<std::string> Line(KernelKeyHost &host,
                                 std::string_view workspace,
                                 std::string_view path) {
  ASSIGN_OR_RETURN(std::string contents, ReadFile(workspace, path));
  ASSIGN_OR_RETURN(std::string digest, host.Sha256(contents));
  return absl::StrCat(digest, "  ", path, "\n");
}

}  // namespace

absl::StatusOr<std::string> RunSha256sum(std::string_view program,
                                         std::string_view bytes) {
  ProgramSetting setting;
  setting.input = bytes;
  std::vector<std::string> argv = {"sha256sum"};
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(program, argv, Capture::kStdout, setting));
  // `DIGEST  -`: the digest, two spaces and the name of standard input.
  if (run.wait_status != 0 || run.output.size() < kDigestDigits) {
    return absl::InternalError("sha256sum failed");
  }
  return run.output.substr(0, kDigestDigits);
}

absl::StatusOr<std::string> ProcessKernelKeyHost::Stdout(
    std::span<const std::string> argv) {
  ASSIGN_OR_RETURN(std::string program, ResolveProgram(argv[0], path_));
  ProgramSetting setting;
  setting.directory = workspace_;
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(program, argv, Capture::kStdout, setting));
  if (run.wait_status != 0) {
    return absl::InternalError(
        absl::StrCat(argv[0], " failed (wait status ", run.wait_status, ")"));
  }
  return std::move(run.output);
}

absl::StatusOr<std::string> ProcessKernelKeyHost::Sha256(
    std::string_view bytes) {
  ASSIGN_OR_RETURN(std::string program, ResolveProgram("sha256sum", path_));
  return RunSha256sum(program, bytes);
}

absl::StatusOr<KernelKeyRequest> KernelKeyRequestFrom(
    std::span<const std::string> flags,
    const absl::flat_hash_map<std::string, std::string> &environment) {
  KernelKeyRequest request;
  request.flags.assign(flags.begin(), flags.end());
  if (auto workspace = environment.find("BUILD_WORKSPACE_DIRECTORY");
      workspace != environment.end()) {
    request.workspace = workspace->second;
  }
  if (auto targets = environment.find("DCFS_KERNEL_TARGETS");
      targets != environment.end()) {
    for (std::string_view target :
         absl::StrSplit(targets->second, ' ', absl::SkipEmpty())) {
      request.targets.emplace_back(target);
    }
  }
  if (request.workspace.empty() || request.targets.empty()) {
    return absl::InvalidArgumentError(
        "needs BUILD_WORKSPACE_DIRECTORY (run it with `bazel run`) and "
        "DCFS_KERNEL_TARGETS");
  }
  return request;
}

absl::StatusOr<std::string> KernelKey(const KernelKeyRequest &request,
                                      KernelKeyHost &host) {
  if (request.targets.empty()) return absl::InvalidArgumentError("no target");
  std::string deps =
      absl::StrCat("deps(", absl::StrJoin(request.targets, " + "), ")");
  ASSIGN_OR_RETURN(
      std::string aquery,
      host.Stdout(Bazel("aquery", request.flags,
                        {"--output=jsonproto", "--include_artifacts=false"},
                        deps)));
  ASSIGN_OR_RETURN(std::vector<std::string> action_keys, ActionKeys(aquery));
  ASSIGN_OR_RETURN(
      std::string query,
      host.Stdout(Bazel(
          "query", {}, {"--output=label"},
          absl::StrCat("filter('^//', kind('source file', ", deps, "))"))));
  std::vector<std::string> sources;
  for (std::string_view label : absl::StrSplit(query, '\n')) {
    if (absl::StartsWith(label, kMainRepository)) {
      sources.push_back(PathOf(label));
    }
  }
  // Another module's files are pinned by its definition, below.
  bool from_here =
      std::ranges::any_of(request.targets, [](std::string_view target) {
        return absl::StartsWith(target, kMainRepository);
      });
  if (sources.empty() && from_here) {
    return absl::InternalError("bazel query lists no source file");
  }
  std::ranges::sort(sources);
  // The repositories of every label of the kernels' dependencies, and of the
  // files that define their rules (`buildfiles`, which lists the .bzl files).
  ASSIGN_OR_RETURN(
      std::string external,
      host.Stdout(Bazel(
          "query", {}, {"--output=label"},
          absl::StrCat("filter('^@', ", deps, " + buildfiles(", deps, "))"))));
  ASSIGN_OR_RETURN(std::string definitions,
                   ExternalDefinitions(host, external));
  ASSIGN_OR_RETURN(std::string definitions_digest, host.Sha256(definitions));
  ASSIGN_OR_RETURN(std::string git, host.Stdout(GitFilesCommand()));

  std::string stream;
  for (const std::string &key : action_keys) {
    absl::StrAppend(&stream, key, "\n");
  }
  for (const std::string &path : sources) {
    ASSIGN_OR_RETURN(std::string line, Line(host, request.workspace, path));
    absl::StrAppend(&stream, line);
  }
  for (std::string_view path : kNamedFiles) {
    ASSIGN_OR_RETURN(std::string line, Line(host, request.workspace, path));
    absl::StrAppend(&stream, line);
  }
  absl::StrAppend(&stream, definitions_digest, "  bazel mod show_repo\n");
  for (std::string_view path : absl::StrSplit(git, '\n', absl::SkipEmpty())) {
    ASSIGN_OR_RETURN(std::string line, Line(host, request.workspace, path));
    absl::StrAppend(&stream, line);
  }
  return host.Sha256(stream);
}

}  // namespace dcfs
