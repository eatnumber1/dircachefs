// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/linux/kernel_tree.h"

#include <fcntl.h>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/environment.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "re2/re2.h"
#include "third_party/linux/config_fragments.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

absl::StatusOr<std::string> ReadFile(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor file, syscalls::open(path, O_RDONLY));
  return ReadAll(file);
}

absl::StatusOr<std::string> FirstLine(std::string_view path) {
  ASSIGN_OR_RETURN(std::string text, ReadFile(path));
  return text.substr(0, text.find('\n'));
}

std::string_view DirectoryOf(std::string_view path) {
  return path.substr(0, path.rfind('/'));
}

std::vector<std::string> Joined(std::vector<std::string> first,
                                const std::vector<std::string> &second) {
  first.insert(first.end(), second.begin(), second.end());
  return first;
}

// The end of a program's output, enough to hold a compiler's error.
std::string LastLines(std::string_view output) {
  constexpr std::ptrdiff_t kLines = 40;  // chosen
  std::vector<std::string_view> lines = absl::StrSplit(output, '\n');
  std::ptrdiff_t first =
      std::max<std::ptrdiff_t>(std::ssize(lines) - kLines, 0);
  return absl::StrJoin(lines.begin() + first, lines.end(), "\n");
}

// One action over the kernel's source, unpacked in the directory `work`. The
// action's own directory is `root`.
class KernelTree {
 public:
  KernelTree(const KernelAction &action, std::string root, std::string work)
      : action_(action),
        root_(std::move(root)),
        work_(std::move(work)),
        build_(absl::StrCat(work_, "/build")),
        config_(absl::StrCat(build_, "/.config")),
        clang_directory_(InRoot(DirectoryOf(action.clang))),
        tools_(InRoot(DirectoryOf(action.wrapper))),
        path_(absl::StrCat(clang_directory_, ":", tools_)) {}

  // Unpacks the source and makes what every action needs beside it.
  absl::Status Prepare();

  // Does what the action's mode says.
  absl::Status Act();

  absl::Status Remove() const { return Run({"rm", "-rf", work_}).status(); }

 private:
  absl::Status Configure();
  absl::Status Build();
  absl::Status PrintEnvironment();
  absl::Status RunOverTree();

  std::string InRoot(std::string_view path) const {
    if (path.starts_with('/')) return std::string(path);
    return absl::StrCat(root_, "/", path);
  }

  // Runs argv[0], a path or a program of the PATH, and returns what `capture`
  // asks for. A failure is an error, with the end of what was captured.
  absl::StatusOr<std::string> Run(const std::vector<std::string> &argv,
                                  Capture capture = Capture::kNothing,
                                  ProgramSetting setting = {}) const;

  // Runs make with `more` after the arguments of every make.
  absl::StatusOr<std::string> Make(const std::vector<std::string> &more,
                                   Capture capture = Capture::kNothing) const;

  // The `-jN` of a parallel make.
  absl::StatusOr<std::string> Jobs() const;

  // The files of the source that may be executed, by their names from there.
  absl::StatusOr<std::vector<std::string>> ExecutableFiles() const;

  // Takes the execute permission off every script that may not keep it, so that
  // a build that runs one fails.
  absl::Status DisarmScripts() const;

  // The libraries of the x86-64 kernel's host programs, in two directories of
  // links of their own: the tree's usr/include also has glibc's headers, which
  // must not come before the sysroot's.
  absl::Status LinkLibraries();

  // Does to the source what the action says of it.
  absl::Status ChangeSource() const;

  // Makes the build's directory with the action's .config.
  absl::Status UseConfig() const;
  absl::Status CheckFragments() const;
  absl::Status CopyOutputs() const;

  // Reads where root/external/REPOSITORY is for each repository.
  absl::Status FindRepositories();
  // `path`, a real path, under root/external if it is in a repository: Bazel
  // keeps a repository's files where --repo_contents_cache says, and whether a
  // file is declared does not depend on that.
  std::string Declared(std::string_view path) const;

  const KernelAction &action_;
  std::string root_;
  std::string work_;
  std::string build_;
  std::string config_;
  std::string clang_directory_;
  std::string tools_;
  std::string path_;
  std::string source_;
  // The real directory of each repository and its name, both with a '/'.
  absl::btree_map<std::string, std::string> repositories_;
};

absl::StatusOr<std::string> KernelTree::Run(
    const std::vector<std::string> &argv, Capture capture,
    ProgramSetting setting) const {
  // The build identity is the same on every machine.
  std::vector<std::pair<std::string, std::string>> environment = {
      {"PATH", path_},
      {"KBUILD_BUILD_TIMESTAMP", "Thu Jan  1 00:00:00 UTC 1970"},
      {"KBUILD_BUILD_USER", "dcfs"},
      {"KBUILD_BUILD_HOST", "dcfs"},
      {"KBUILD_BUILD_VERSION", "1"}};
  ASSIGN_OR_RETURN(std::string program, ResolveProgram(argv.front(), path_));
  setting.environment = environment;
  ASSIGN_OR_RETURN(ProgramRun run, RunProgram(program, argv, capture, setting));
  if (run.wait_status == 0) return std::move(run.output);
  return InternalErrorBuilder() << absl::StrJoin(argv, " ") << " failed\n"
                                << LastLines(run.output);
}

absl::StatusOr<std::string> KernelTree::Make(
    const std::vector<std::string> &more, Capture capture) const {
  std::vector<std::string> argv = {"make", "-C", source_,
                                   absl::StrCat("O=", build_)};
  for (std::string_view argument : action_.make_args) {
    argv.push_back(absl::StrReplaceAll(
        argument, {{"{tools}", tools_}, {"{work}", work_}}));
  }
  return Run(Joined(std::move(argv), more), capture);
}

absl::StatusOr<std::string> KernelTree::Jobs() const {
  if (!action_.jobs.empty()) return absl::StrCat("-j", action_.jobs);
  ASSIGN_OR_RETURN(std::string cpus, Run({"nproc"}, Capture::kStdout));
  return absl::StrCat("-j", absl::StripAsciiWhitespace(cpus));
}

absl::StatusOr<std::vector<std::string>> KernelTree::ExecutableFiles() const {
  ASSIGN_OR_RETURN(
      std::string found,
      Run({"find", ".", "-type", "f", "-perm", "/111", "-printf", "%P\\n"},
          Capture::kStdout, {.directory = source_}));
  std::vector<std::string> names =
      absl::StrSplit(found, '\n', absl::SkipEmpty());
  absl::c_sort(names);
  return names;
}

absl::Status KernelTree::DisarmScripts() const {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ExecutableFiles());
  std::vector<std::string> disarmed;
  for (const std::string &name : names) {
    ASSIGN_OR_RETURN(std::string line,
                     FirstLine(absl::StrCat(source_, "/", name)));
    if (!MayStayExecutable(line)) disarmed.push_back(name);
  }
  if (disarmed.empty()) return absl::OkStatus();
  return Run(Joined({"chmod", "a-x", "--"}, disarmed), Capture::kNothing,
             {.directory = source_})
      .status();
}

absl::Status KernelTree::LinkLibraries() {
  RETURN_IF_ERROR(Run({"clang", "-c", "-o", absl::StrCat(work_, "/eu_search.o"),
                       action_.eu_search})
                      .status());
  std::string headers = absl::StrCat(work_, "/hostinc");
  std::string libraries = absl::StrCat(work_, "/hostlib");
  // 6.12's vdso Makefile runs a script as `sh FILE`: the machine's shell, which
  // make runs in any case, is on the PATH with nothing else of its directory.
  std::string shell = absl::StrCat(work_, "/shell");
  RETURN_IF_ERROR(Run({"mkdir", headers, libraries, shell}).status());
  std::string usr = absl::StrCat(InRoot(action_.library_tree), "/usr/");
  std::vector<std::string> link = {"ln", "-s", "-t", headers};
  for (std::string_view name :
       {"libelf.h", "gelf.h", "nlist.h", "zlib.h", "zconf.h", "zstd.h",
        "zstd_errors.h", "zdict.h", "elfutils"}) {
    link.push_back(absl::StrCat(usr, "include/", name));
  }
  RETURN_IF_ERROR(Run(link).status());
  link = {"ln", "-s", "-t", libraries};
  for (std::string_view name : {"libelf.a", "libz.a", "libzstd.a"}) {
    link.push_back(absl::StrCat(usr, "lib/x86_64-linux-gnu/", name));
  }
  RETURN_IF_ERROR(Run(link).status());
  absl::StrAppend(&path_, ":", shell);
  return syscalls::symlink("/bin/sh", absl::StrCat(shell, "/sh"));
}

absl::Status KernelTree::ChangeSource() const {
  if (!action_.overlay.empty()) {
    RETURN_IF_ERROR(
        Run({"tar", "-xf", action_.overlay, "-C", source_}).status());
  }
  for (std::string_view patch : action_.patches) {
    RETURN_IF_ERROR(
        Run({"patch", "-s", "-p1", "-d", source_, "-i", InRoot(patch)})
            .status());
  }
  for (std::string_view added : action_.added) {
    std::pair<std::string, std::string> files =
        absl::StrSplit(added, absl::MaxSplits('=', 1));
    RETURN_IF_ERROR(
        Run({"cp", files.second, absl::StrCat(source_, "/", files.first)})
            .status());
  }
  for (std::string_view edit : action_.edits) {
    std::pair<std::string, std::string> parts =
        absl::StrSplit(edit, absl::MaxSplits('=', 1));
    std::string file = absl::StrCat(source_, "/", parts.first);
    ASSIGN_OR_RETURN(std::string before, ReadFile(file));
    RETURN_IF_ERROR(Run({"sed", "-i", "-E", parts.second, file}).status());
    ASSIGN_OR_RETURN(std::string after, ReadFile(file));
    if (before == after) {
      return FailedPreconditionErrorBuilder() << "no change by " << edit;
    }
  }
  return absl::OkStatus();
}

absl::Status KernelTree::Prepare() {
  RETURN_IF_ERROR(Run({"tar", "-xJf", action_.tarball, "-C", work_}).status());
  // The one directory of the archive.
  ASSIGN_OR_RETURN(std::string name, Run({"ls", work_}, Capture::kStdout));
  source_ = absl::StrCat(work_, "/", absl::StripAsciiWhitespace(name));
  RETURN_IF_ERROR(DisarmScripts());
  RETURN_IF_ERROR(ChangeSource());
  return action_.library_tree.empty() ? absl::OkStatus() : LinkLibraries();
}

absl::Status KernelTree::UseConfig() const {
  RETURN_IF_ERROR(Run({"mkdir", build_}).status());
  return Run({"cp", action_.config, config_}).status();
}

absl::Status KernelTree::CheckFragments() const {
  ASSIGN_OR_RETURN(std::string config, ReadFile(config_));
  std::vector<ConfigFragment> fragments;
  for (const std::string &name : action_.fragments) {
    ASSIGN_OR_RETURN(std::string text, ReadFile(name));
    fragments.push_back({.name = name, .text = std::move(text)});
  }
  std::vector<std::string> problems = FragmentProblems(config, fragments);
  if (problems.empty()) return absl::OkStatus();
  return FailedPreconditionErrorBuilder() << absl::StrJoin(problems, "\n");
}

absl::Status KernelTree::CopyOutputs() const {
  for (std::string_view output : action_.outputs) {
    std::pair<std::string, std::string> files =
        absl::StrSplit(output, absl::MaxSplits('=', 1));
    RETURN_IF_ERROR(
        Run({"cp", absl::StrCat(build_, "/", files.first), files.second})
            .status());
  }
  return absl::OkStatus();
}

absl::Status KernelTree::Configure() {
  RETURN_IF_ERROR(Make({action_.base}).status());
  // It says what it merges, which is of no use here.
  RETURN_IF_ERROR(
      Run(Joined({absl::StrCat(source_, "/scripts/kconfig/merge_config.sh"),
                  "-m", "-O", build_, config_},
                 action_.fragments),
          Capture::kStdout)
          .status());
  RETURN_IF_ERROR(Make({"olddefconfig"}).status());
  RETURN_IF_ERROR(CheckFragments());
  return CopyOutputs();
}

absl::Status KernelTree::Build() {
  RETURN_IF_ERROR(UseConfig());
  RETURN_IF_ERROR(Make({"olddefconfig"}).status());
  RETURN_IF_ERROR(CheckFragments());
  ASSIGN_OR_RETURN(std::string jobs, Jobs());
  RETURN_IF_ERROR(Make(Joined({jobs}, action_.targets)).status());
  return CopyOutputs();
}

absl::Status KernelTree::FindRepositories() {
  std::string external = InRoot("external");
  ASSIGN_OR_RETURN(std::string names, Run({"ls", external}, Capture::kStdout));
  for (std::string_view name : absl::StrSplit(names, '\n', absl::SkipEmpty())) {
    std::string link = absl::StrCat(external, "/", name);
    ASSIGN_OR_RETURN(std::string real, syscalls::realpath(link));
    repositories_[absl::StrCat(real, "/")] = absl::StrCat(link, "/");
  }
  return absl::OkStatus();
}

std::string KernelTree::Declared(std::string_view path) const {
  for (const auto &[real, name] : repositories_) {
    if (path.starts_with(real)) {
      return absl::StrCat(name, path.substr(real.size()));
    }
  }
  return std::string(path);
}

absl::Status KernelTree::PrintEnvironment() {
  RETURN_IF_ERROR(FindRepositories());
  ASSIGN_OR_RETURN(std::vector<std::string> names, ExecutableFiles());
  for (const std::string &name : names) {
    ASSIGN_OR_RETURN(std::string line,
                     FirstLine(absl::StrCat(source_, "/", name)));
    if (line.starts_with("#!")) absl::PrintF("shebang %s %s\n", line, name);
  }
  for (const std::string &tool : action_.used) {
    absl::StatusOr<std::string> program = ResolveProgram(tool, path_);
    absl::PrintF("used %s %s\n", tool, program.ok() ? *program : "");
  }
  for (std::string_view directory : absl::StrSplit(path_, ':')) {
    ASSIGN_OR_RETURN(std::string real, syscalls::realpath(directory));
    std::string declared = Declared(absl::StrCat(real, "/"));
    absl::PrintF("path %s\n", declared.substr(0, declared.size() - 1));
  }
  static const absl::NoDestructor<RE2> kLoaded(R"(calling init: (/.*))");
  for (std::string_view name : {"clang", "ld.lld"}) {
    ASSIGN_OR_RETURN(
        std::string log,
        Run({"env", "LD_DEBUG=libs", absl::StrCat(clang_directory_, "/", name),
             "--version"},
            Capture::kOutput));
    std::string_view rest = log;
    std::string object;
    while (RE2::FindAndConsume(&rest, *kLoaded, &object)) {
      absl::PrintF("loaded %s %s\n", name, Declared(object));
    }
  }
  for (const std::string &tool : action_.absent) {
    absl::PrintF("absent %s %s\n", tool,
                 ResolveProgram(tool, path_).ok() ? "found" : "absent");
  }
  return absl::OkStatus();
}

absl::Status KernelTree::RunOverTree() {
  RETURN_IF_ERROR(UseConfig());
  RETURN_IF_ERROR(Make({"olddefconfig"}, Capture::kOutput).status());
  // The tree is what the kernel of that .config is built from.
  RETURN_IF_ERROR(
      Run({"diff", config_, action_.config}, Capture::kOutput).status());
  ASSIGN_OR_RETURN(std::string jobs, Jobs());
  // objtool and BTF run Debian tools that neither the headers nor the compile
  // commands need.
  std::vector<std::string> off = {"CONFIG_OBJTOOL=", "CONFIG_DEBUG_INFO_BTF="};
  RETURN_IF_ERROR(
      Make(Joined(off, {jobs, "prepare"}), Capture::kOutput).status());
  ASSIGN_OR_RETURN(
      std::string log,
      Make(Joined(Joined(off, {"V=1"}), action_.targets), Capture::kOutput));
  // tee(1) writes the file; its copy on the standard output is not kept.
  RETURN_IF_ERROR(Run({"tee", absl::StrCat(work_, "/compile.log")},
                      Capture::kStdout, {.input = log})
                      .status());
  std::vector<std::string> command;
  command.reserve(action_.command.size());
  for (std::string_view argument : action_.command) {
    command.push_back(absl::StrReplaceAll(
        argument, {{"{root}", root_}, {"{src}", source_}, {"{work}", work_}}));
  }
  return Run(command, Capture::kNothing, {.directory = build_}).status();
}

absl::Status KernelTree::Act() {
  if (action_.mode == "config") return Configure();
  if (action_.mode == "build") return Build();
  if (action_.mode == "toolenv") return PrintEnvironment();
  if (action_.mode == "run") return RunOverTree();
  return InvalidArgumentErrorBuilder() << "not a mode: " << action_.mode;
}

}  // namespace

absl::StatusOr<KernelAction> ParseKernelAction(
    std::span<const std::string> arguments) {
  if (arguments.empty()) return InvalidArgumentErrorBuilder() << "no mode";
  KernelAction action;
  action.mode = arguments.front();
  absl::flat_hash_map<std::string_view, std::reference_wrapper<std::string>>
      values = {{"--tarball", action.tarball},
                {"--clang", action.clang},
                {"--wrapper", action.wrapper},
                {"--library_tree", action.library_tree},
                {"--eu_search", action.eu_search},
                {"--base", action.base},
                {"--config", action.config},
                {"--jobs", action.jobs},
                {"--overlay", action.overlay}};
  absl::flat_hash_map<std::string_view,
                      std::reference_wrapper<std::vector<std::string>>>
      lists = {
          {"--make_arg", action.make_args}, {"--fragment", action.fragments},
          {"--patch", action.patches},      {"--target", action.targets},
          {"--output", action.outputs},     {"--used", action.used},
          {"--absent", action.absent},      {"--edit", action.edits},
          {"--add", action.added}};
  arguments = arguments.subspan(1);
  while (!arguments.empty() && arguments.front() != "--") {
    std::pair<std::string_view, std::string_view> flag =
        absl::StrSplit(arguments.front(), absl::MaxSplits('=', 1));
    if (auto value = values.find(flag.first); value != values.end()) {
      value->second.get() = flag.second;
    } else if (auto list = lists.find(flag.first); list != lists.end()) {
      list->second.get().emplace_back(flag.second);
    } else {
      return InvalidArgumentErrorBuilder()
             << "not a flag: " << arguments.front();
    }
    arguments = arguments.subspan(1);
  }
  if (!arguments.empty()) {
    action.command.assign(arguments.begin() + 1, arguments.end());
  }
  return action;
}

absl::Status RunKernelAction(const KernelAction &action) {
  ASSIGN_OR_RETURN(auto variables, ReadEnvironment());
  auto temporary = variables.find("TMPDIR");
  ASSIGN_OR_RETURN(
      std::string work,
      syscalls::mkdtemp(absl::StrCat(
          temporary == variables.end() ? "/tmp" : temporary->second,
          "/kernel.XXXXXX")));
  ASSIGN_OR_RETURN(std::string root, syscalls::getcwd());
  KernelTree tree(action, std::move(root), std::move(work));
  absl::Status status = tree.Prepare();
  if (status.ok()) status = tree.Act();
  absl::Status removed = tree.Remove();
  return status.ok() ? removed : status;
}

bool MayStayExecutable(std::string_view line) {
  if (!line.starts_with("#!")) return true;
  std::vector<std::string_view> words =
      absl::StrSplit(line.substr(2), absl::ByAnyChar(" \t"), absl::SkipEmpty());
  static const absl::NoDestructor<std::vector<std::string_view>> kInterpreters(
      {"/usr/bin/env", "/bin/sh", "/bin/bash"});
  return !words.empty() && absl::c_linear_search(*kInterpreters, words.front());
}

}  // namespace dcfs
