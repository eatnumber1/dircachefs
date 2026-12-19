// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/stage.h"

#include <bits/types/sigset_t.h>
#include <fcntl.h>
#include <linux/limits.h>
#include <sys/stat.h>

// sigemptyset(3), sigaddset(3), SIG_BLOCK and the SIG* names:
// misc-include-cleaner attributes them to this C header, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header.
#include <signal.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"
#include "tools/environment.h"

namespace dcfs {
namespace {

// chosen: rwxr-xr-x, what Bazel gives a directory of outputs; the staged
// user may enter and read, not change.
constexpr mode_t kDirectoryMode = 0755;
// chosen: a copy is read-only as Bazel's outputs are: r--r--r--, and
// r-xr-xr-x for a file that is executable.
constexpr mode_t kReadOnlyMode = 0444;
constexpr mode_t kReadOnlyExecutableMode = 0555;
// chosen: an execute bit of the user, group or other makes a file executable.
constexpr mode_t kExecuteBits = S_IXUSR | S_IXGRP | S_IXOTH;
// chosen: rwx------, what a directory needs for its owner to remove it.
constexpr mode_t kOwnerOnlyMode = 0700;
// chosen: 64 KiB per read of a copy; the copy does not depend on it.
constexpr size_t kCopyBytes = 65536;

// Where Bazel keeps a test's runfiles, and the part of their path that CI's
// sandbox repeats below its root.
constexpr std::string_view kOutputRoot = "/bazel-out/";
constexpr std::string_view kFallbackOutput = "bazel-out/k8-fastbuild/bin/";
constexpr std::string_view kExecroot = "execroot/_main/";
// chosen: the number of a sandbox's directory in CI's paths; it only makes the
// path as long as CI's.
constexpr std::string_view kSandboxes = "sandbox/processwrapper-sandbox/1234/";
// The README section that says what a test that fails here should change.
constexpr std::string_view kRule = "tools/README.md, section \"stage\"";

// "WHAT; fix: FIX; see RULE", as every refusal of the launcher is.
absl::Status Refusal(std::string_view what, std::string_view fix) {
  return InvalidArgumentErrorBuilder()
         << what << "; fix: " << fix << "; see " << kRule;
}

}  // namespace

absl::StatusOr<struct stat> StageOperations::Stat(std::string_view path,
                                                  int flags) const {
  return BackingFstatat(DirFd::Cwd(), path, flags);
}

absl::StatusOr<std::string> StageOperations::RealPath(
    std::string_view path) const {
  return syscalls::realpath(path);
}

absl::StatusOr<std::string> StageOperations::MakeTemporaryDirectory(
    std::string_view pattern) const {
  return syscalls::mkdtemp(pattern);
}

absl::Status StageOperations::MakeDirectory(std::string_view path,
                                            mode_t mode) const {
  return BackingMkdirat(DirFd::Cwd(), path, mode);
}

absl::StatusOr<std::vector<std::string>> StageOperations::List(
    std::string_view path) const {
  return ListDirectory(path);
}

absl::StatusOr<std::string> StageOperations::ReadLink(
    std::string_view path) const {
  absl::FixedArray<char> target(PATH_MAX);
  ASSIGN_OR_RETURN(
      size_t size,
      BackingReadlinkat(DirFd::Cwd(), path, target.data(), target.size()));
  return std::string(target.data(), size);
}

absl::Status StageOperations::SymLink(std::string_view target,
                                      std::string_view path) const {
  return BackingSymlinkat(target, DirFd::Cwd(), path);
}

absl::Status StageOperations::Link(std::string_view from,
                                   std::string_view to) const {
  return BackingLinkat(DirFd::Cwd(), from, DirFd::Cwd(), to, AT_SYMLINK_FOLLOW);
}

absl::StatusOr<FileDescriptor> StageOperations::Open(std::string_view path,
                                                     int flags,
                                                     mode_t mode) const {
  return BackingOpenat(DirFd::Cwd(), path, flags, mode);
}

absl::Status StageOperations::Copy(const FileDescriptor &from,
                                   const FileDescriptor &to) const {
  absl::FixedArray<char> buffer(kCopyBytes);
  for (off_t done = 0;;) {
    ASSIGN_OR_RETURN(size_t read,
                     BackingPread(from, buffer.data(), buffer.size(), done));
    if (read == 0) return absl::OkStatus();
    // A short write is made up for by the next read, which starts where the
    // write stopped.
    ASSIGN_OR_RETURN(size_t wrote,
                     BackingPwrite(to, buffer.data(), read, done));
    done += static_cast<off_t>(wrote);
  }
}

absl::Status StageOperations::SetMode(const FileDescriptor &file,
                                      mode_t mode) const {
  return BackingFchmod(file, mode);
}

absl::Status StageOperations::SetModeOf(std::string_view path,
                                        mode_t mode) const {
  return BackingFchmodat(DirFd::Cwd(), path, mode, 0);
}

absl::Status StageOperations::Chown(std::string_view path, uid_t uid,
                                    gid_t gid) const {
  return BackingFchownat(DirFd::Cwd(), path, uid, gid, AT_SYMLINK_NOFOLLOW);
}

absl::Status StageOperations::Remove(std::string_view path, int flags) const {
  return BackingUnlinkat(DirFd::Cwd(), path, flags);
}

absl::StatusOr<absl::flat_hash_map<std::string, std::string>>
StageOperations::Environment() const {
  return ReadEnvironment();
}

absl::StatusOr<ProgramRun> StageOperations::Run(
    std::string_view path, std::span<const std::string> argv,
    const ProgramSetting &setting) const {
  return RunProgram(path, argv, Capture::kNothing, setting);
}

namespace {

// The directories below `base` that `relative` names, all new.
absl::Status MakeDirectories(const StageOperations &operations,
                             std::string_view base, std::string_view relative) {
  std::string path(base);
  for (std::string_view part :
       absl::StrSplit(relative, '/', absl::SkipEmpty())) {
    absl::StrAppend(&path, "/", part);
    RETURN_IF_ERROR(operations.MakeDirectory(path, kDirectoryMode));
  }
  return absl::OkStatus();
}

// The path of the runfiles from Bazel's output root on, as CI's sandbox has it;
// without one in the path, where bazel-out/k8-fastbuild/bin would hold them.
std::string OutputPath(std::string_view runfiles) {
  size_t at = runfiles.find(kOutputRoot);
  if (at != std::string_view::npos) {
    return std::string(runfiles.substr(at + 1));
  }
  size_t slash = runfiles.rfind('/');
  return absl::StrCat(kFallbackOutput, runfiles.substr(slash + 1));
}

}  // namespace

// NOLINTNEXTLINE(misc-no-recursion): the tree is as deep as the one staged.
absl::Status RemoveTree(std::string_view path,
                        const StageOperations &operations) {
  ASSIGN_OR_RETURN(struct stat st, operations.Stat(path, AT_SYMLINK_NOFOLLOW));
  if (!S_ISDIR(st.st_mode)) return operations.Remove(path, 0);
  // A directory that is not writable cannot lose its entries; one of ours
  // may be made so.
  absl::Status result = operations.SetModeOf(path, kOwnerOnlyMode);
  ASSIGN_OR_RETURN(std::vector<std::string> names, operations.List(path));
  for (const std::string &name : names) {
    result.Update(RemoveTree(absl::StrCat(path, "/", name), operations));
  }
  result.Update(operations.Remove(path, AT_REMOVEDIR));
  return result;
}

namespace {

// A new directory in `parent` whose path is as long as CI's root, if that
// leaves room; mkdtemp(3) names it, so that two tests never share one. Its
// mode is the directory mode, not mkdtemp's: the staged user must enter it.
absl::StatusOr<std::string> MakeRoot(const StageOperations &operations,
                                     std::string_view parent) {
  constexpr std::string_view kStem = "stage.";
  constexpr std::string_view kRandom = "XXXXXX";
  size_t used = parent.size() + 1 + kStem.size() + kRandom.size();
  size_t padding = used < kCiRootBytes ? kCiRootBytes - used : 0;
  std::string pattern = absl::StrCat(parent, "/", kStem);
  pattern.append(padding, '_');
  absl::StrAppend(&pattern, kRandom);
  ASSIGN_OR_RETURN(std::string root,
                   operations.MakeTemporaryDirectory(pattern));
  if (absl::Status mode = operations.SetModeOf(root, kDirectoryMode);
      !mode.ok()) {
    RemoveTree(root, operations).IgnoreError();
    return mode;
  }
  return root;
}

// Makes the store and the farm below one root, one directory and file after
// another.
class Stager {
 public:
  explicit Stager(const StageOperations &operations)
      : operations_(operations) {}

  // Stages the directory `source` as `store` and `farm`.
  // NOLINTNEXTLINE(misc-no-recursion): the tree is as deep as the runfiles.
  absl::Status Directory(const std::string &source, const std::string &store,
                         const std::string &farm) {
    ASSIGN_OR_RETURN(struct stat self, operations_.Stat(source, 0));
    std::pair<dev_t, ino_t> id = {self.st_dev, self.st_ino};
    if (std::ranges::find(ancestors_, id) != ancestors_.end()) {
      return Refusal(
          absl::StrCat(source, " is its own ancestor (a symlink loop)"),
          "remove the loop from the test's data");
    }
    ancestors_.push_back(id);
    RETURN_IF_ERROR(operations_.MakeDirectory(store, kDirectoryMode));
    RETURN_IF_ERROR(operations_.MakeDirectory(farm, kDirectoryMode));
    ASSIGN_OR_RETURN(std::vector<std::string> names, operations_.List(source));
    for (const std::string &name : names) {
      RETURN_IF_ERROR(Entry(absl::StrCat(source, "/", name),
                            absl::StrCat(store, "/", name),
                            absl::StrCat(farm, "/", name)));
    }
    ancestors_.pop_back();
    return absl::OkStatus();
  }

  const StageCounts &counts() const { return counts_; }

 private:
  // One entry of a directory: a directory, a file or a symlink to either.
  // NOLINTNEXTLINE(misc-no-recursion): the tree is as deep as the runfiles.
  absl::Status Entry(const std::string &source, const std::string &store,
                     const std::string &farm) {
    ASSIGN_OR_RETURN(struct stat own,
                     operations_.Stat(source, AT_SYMLINK_NOFOLLOW));
    absl::StatusOr<struct stat> target = operations_.Stat(source, 0);
    if (S_ISLNK(own.st_mode) && !target.ok() &&
        StatusToErrno(target.status()) == ENOENT) {
      return Dangling(source, farm);
    }
    RETURN_IF_ERROR(target.status());
    if (S_ISDIR(target->st_mode)) return Directory(source, store, farm);
    if (!S_ISREG(target->st_mode)) {
      return Refusal(absl::StrCat(source, " is neither a file nor a directory"),
                     "leave it out of the test's data");
    }
    RETURN_IF_ERROR(File(source, store, *target));
    return operations_.SymLink(store, farm);
  }

  // A symlink whose target is gone stays as it was.
  absl::Status Dangling(const std::string &source, const std::string &farm) {
    ASSIGN_OR_RETURN(std::string target, operations_.ReadLink(source));
    ++counts_.symlinks;
    return operations_.SymLink(target, farm);
  }

  // The store's `store` file: a link of `source`, else a read-only
  // copy.
  absl::Status File(const std::string &source, const std::string &store,
                    const struct stat &stat) {
    if (operations_.Link(source, store).ok()) {
      ++counts_.linked;
      return absl::OkStatus();
    }
    ASSIGN_OR_RETURN(FileDescriptor from,
                     operations_.Open(source, O_RDONLY, 0));
    ASSIGN_OR_RETURN(
        FileDescriptor to,
        operations_.Open(store, O_WRONLY | O_CREAT | O_EXCL, kOwnerOnlyMode));
    RETURN_IF_ERROR(operations_.Copy(from, to));
    ++counts_.copied;
    return operations_.SetMode(to, (stat.st_mode & kExecuteBits) != 0
                                       ? kReadOnlyExecutableMode
                                       : kReadOnlyMode);
  }

  const StageOperations &operations_;
  StageCounts counts_;
  // The directories being staged, so that a symlink back to one is refused.
  std::vector<std::pair<dev_t, ino_t>> ancestors_;
};

}  // namespace

absl::StatusOr<Staged> Stage(std::string_view runfiles, std::string_view parent,
                             const StageOperations &operations) {
  ASSIGN_OR_RETURN(std::string real, operations.RealPath(runfiles));
  ASSIGN_OR_RETURN(std::string root, MakeRoot(operations, parent));
  std::string output = OutputPath(real);
  Staged staged = {.root = root};
  absl::Status built = [&]() -> absl::Status {
    std::string store_base = absl::StrCat(root, "/", kExecroot);
    std::string farm_base = absl::StrCat(root, "/", kSandboxes, kExecroot);
    size_t slash = output.rfind('/');
    std::string_view above = std::string_view(output).substr(0, slash);
    RETURN_IF_ERROR(
        MakeDirectories(operations, root, absl::StrCat(kExecroot, above)));
    RETURN_IF_ERROR(MakeDirectories(
        operations, root, absl::StrCat(kSandboxes, kExecroot, above)));
    Stager stager(operations);
    staged.runfiles = absl::StrCat(farm_base, output);
    RETURN_IF_ERROR(stager.Directory(real, absl::StrCat(store_base, output),
                                     staged.runfiles));
    staged.counts = stager.counts();
    return absl::OkStatus();
  }();
  if (!built.ok()) {
    RemoveTree(root, operations).IgnoreError();
    return built;
  }
  return staged;
}

std::optional<ChildCredentials> CredentialsOf(uid_t euid) {
  if (euid != 0) return std::nullopt;
  return kCiUser;
}

namespace {

using Environment = absl::flat_hash_map<std::string, std::string>;

// The variable `name`, if the environment has it.
std::optional<std::string> Variable(const Environment &environment,
                                    std::string_view name) {
  auto found = environment.find(name);
  if (found == environment.end()) return std::nullopt;
  return found->second;
}

// The directory of the absolute `path`, which Bazel gives every one of its
// variables.
std::string_view DirectoryOf(std::string_view path) {
  return path.substr(0, path.rfind('/'));
}

// The directory that holds the staged tree: beside the test's TEST_TMPDIR if
// that is on the runfiles' file system, where hard links reach; else beside the
// XML file; else beside TEST_TMPDIR, where files are copied.
absl::StatusOr<std::string> StagingParent(const StageOperations &operations,
                                          const Environment &environment,
                                          std::string_view runfiles) {
  std::optional<std::string> temporary = Variable(environment, "TEST_TMPDIR");
  if (!temporary.has_value()) {
    return Refusal("TEST_TMPDIR is not set",
                   "run the launcher as a Bazel test does (--run_under or a "
                   "staged_test)");
  }
  std::vector<std::string> candidates = {std::string(DirectoryOf(*temporary))};
  if (std::optional<std::string> xml = Variable(environment, "XML_OUTPUT_FILE");
      xml.has_value()) {
    candidates.emplace_back(DirectoryOf(*xml));
  }
  ASSIGN_OR_RETURN(struct stat tree, operations.Stat(runfiles, 0));
  for (const std::string &candidate : candidates) {
    absl::StatusOr<struct stat> beside = operations.Stat(candidate, 0);
    // A directory that is not there is not one to build in; any other
    // failure is the launch's.
    if (!beside.ok() && StatusToErrno(beside.status()) == ENOENT) continue;
    RETURN_IF_ERROR(beside.status());
    if (beside->st_dev == tree.st_dev) return candidate;
  }
  return candidates.front();
}

// Whether `user` may write to what `st` is, by the mode alone.
bool WritableBy(const struct stat &st, const ChildCredentials &user) {
  if (st.st_uid == user.uid) return (st.st_mode & S_IWUSR) != 0;
  if (st.st_gid == user.gid) return (st.st_mode & S_IWGRP) != 0;
  return (st.st_mode & S_IWOTH) != 0;
}

// `path` made the user's if it is there and the user cannot write it.
absl::Status MakeWritable(const StageOperations &operations,
                          std::string_view path, const ChildCredentials &user) {
  absl::StatusOr<struct stat> st = operations.Stat(path, 0);
  if (!st.ok()) {
    // A file that is not there yet, as the test's own may be, is the test's.
    if (StatusToErrno(st.status()) == ENOENT) return absl::OkStatus();
    return st.status();
  }
  if (WritableBy(*st, user)) return absl::OkStatus();
  return operations.Chown(path, user.uid, user.gid);
}

// The places a test writes: its temporary and output directories, and the
// directories (and files that are there) of the files Bazel names it.
absl::Status MakeWritableForTest(const StageOperations &operations,
                                 const Environment &environment,
                                 const ChildCredentials &user) {
  for (std::string_view name :
       {"TEST_TMPDIR", "TEST_UNDECLARED_OUTPUTS_DIR",
        "TEST_UNDECLARED_OUTPUTS_ANNOTATIONS_DIR", "COVERAGE_DIR"}) {
    if (std::optional<std::string> path = Variable(environment, name)) {
      RETURN_IF_ERROR(MakeWritable(operations, *path, user));
    }
  }
  for (std::string_view name :
       {"XML_OUTPUT_FILE", "TEST_PREMATURE_EXIT_FILE", "TEST_SHARD_STATUS_FILE",
        "TEST_WARNINGS_OUTPUT_FILE", "TEST_INFRASTRUCTURE_FAILURE_FILE",
        "TEST_LOGSPLITTER_OUTPUT_FILE"}) {
    if (std::optional<std::string> path = Variable(environment, name)) {
      RETURN_IF_ERROR(MakeWritable(operations, *path, user));
      RETURN_IF_ERROR(MakeWritable(operations, DirectoryOf(*path), user));
    }
  }
  return absl::OkStatus();
}

// `path` with the directory `from` at its start replaced by `to`.
std::string Moved(std::string_view path, std::string_view from,
                  std::string_view to) {
  if (!path.starts_with(from)) return std::string(path);
  return absl::StrCat(to, path.substr(from.size()));
}

// The test, run in the tree `staged` of the runfiles `real`, as `request` says.
absl::StatusOr<int> RunStaged(const StageOperations &operations,
                              const LaunchRequest &request,
                              const Staged &staged, std::string_view real,
                              std::string_view workspace) {
  std::vector<std::pair<std::string, std::string>> environment = {
      {std::string(kStagedVariable), "1"}};
  for (std::string_view name :
       {"TEST_SRCDIR", "RUNFILES_DIR", "JAVA_RUNFILES", "PYTHON_RUNFILES"}) {
    if (request.environment.contains(name)) {
      environment.emplace_back(name, staged.runfiles);
    }
  }
  // What CI's tree has is a writable home of the running user, not Bazel's
  // value: HOME on an executor is /root, which uid 1001 may not write, and a
  // tool that keeps state there (a UML guest's .uml) fails. So the home is the
  // temporary directory, which is the user's.
  if (request.credentials.has_value()) {
    environment.emplace_back("HOME", request.environment.at("TEST_TMPDIR"));
  }
  std::vector<std::string> argv = request.argv;
  argv.front() = Moved(Moved(argv.front(), real, staged.runfiles),
                       request.environment.at("TEST_SRCDIR"), staged.runfiles);
  std::string directory = absl::StrCat(staged.runfiles, "/", workspace);
  ASSIGN_OR_RETURN(
      ProgramRun run,
      operations.Run(argv.front(), argv,
                     {.directory = directory,
                      .environment = environment,
                      .forwarded_signals = request.forwarded_signals,
                      .credentials = request.credentials,
                      .die_with_caller = true}));
  return run.wait_status;
}

}  // namespace

absl::StatusOr<Launched> Launch(const LaunchRequest &request,
                                const StageOperations &operations) {
  if (request.argv.empty()) {
    return Refusal("no test to run",
                   "give the test as the launcher's argument");
  }
  if (!request.stage) {
    ASSIGN_OR_RETURN(
        ProgramRun run,
        operations.Run(request.argv.front(), request.argv,
                       {.forwarded_signals = request.forwarded_signals}));
    return Launched{.wait_status = run.wait_status,
                    .cleanup = absl::OkStatus()};
  }
  std::optional<std::string> srcdir =
      Variable(request.environment, "TEST_SRCDIR");
  std::optional<std::string> workspace =
      Variable(request.environment, "TEST_WORKSPACE");
  if (!srcdir.has_value() || !workspace.has_value()) {
    return Refusal("TEST_SRCDIR or TEST_WORKSPACE is not set",
                   "run the launcher as a Bazel test does (--run_under or a "
                   "staged_test)");
  }
  if (request.environment.contains("RUNFILES_MANIFEST_FILE")) {
    return Refusal("the test has a runfiles manifest, not a runfiles tree",
                   "run it with directory runfiles (--enable_runfiles); the "
                   "executors have them");
  }
  ASSIGN_OR_RETURN(std::string real, operations.RealPath(*srcdir));
  ASSIGN_OR_RETURN(std::string parent,
                   StagingParent(operations, request.environment, real));
  if (request.credentials.has_value()) {
    RETURN_IF_ERROR(MakeWritableForTest(operations, request.environment,
                                        *request.credentials));
  }
  ASSIGN_OR_RETURN(Staged staged, Stage(real, parent, operations));
  absl::StatusOr<int> status =
      RunStaged(operations, request, staged, real, *workspace);
  absl::Status cleanup = RemoveTree(staged.root, operations);
  RETURN_IF_ERROR(status.status());
  return Launched{.wait_status = *status, .cleanup = cleanup};
}

namespace {

// The signals a test may be sent to end it (Bazel's timeout sends SIGTERM),
// which the launcher passes on instead of dying of them.
absl::StatusOr<FileDescriptor> BlockedSignals() {
  sigset_t set;
  sigemptyset(&set);
  for (int signal : {SIGTERM, SIGINT, SIGHUP, SIGQUIT, SIGUSR1, SIGUSR2}) {
    sigaddset(&set, signal);
  }
  // pthread_sigmask(3) fails only with EINVAL, for an invalid `how`.
  syscalls::pthread_sigmask(SIG_BLOCK, set).IgnoreError();
  return syscalls::signalfd(set);
}

}  // namespace

absl::StatusOr<std::vector<std::string>> ReadArguments(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  ASSIGN_OR_RETURN(std::string text, ReadAll(fd));
  std::vector<std::string> arguments;
  if (text.empty()) return arguments;
  // Each argument ends with a NUL: the piece after the last is not one.
  std::string_view body = text;
  if (body.ends_with('\0')) body.remove_suffix(1);
  for (std::string_view argument : absl::StrSplit(body, '\0')) {
    arguments.emplace_back(argument);
  }
  return arguments;
}

void ReportCleanup(const absl::Status &cleanup) {
  if (cleanup.ok()) return;
  absl::FPrintF(stderr, "stage: the staged tree stays: %s\n",
                cleanup.ToString());
}

absl::StatusOr<int> RunLauncher(std::string_view arguments_path,
                                const StageOperations &operations) {
  ASSIGN_OR_RETURN(FileDescriptor signals, BlockedSignals());
  ASSIGN_OR_RETURN(std::vector<std::string> arguments,
                   ReadArguments(arguments_path));
  // The first is the launcher; an empty file has none to drop.
  arguments.erase(
      arguments.begin(),
      arguments.begin() + std::min<std::ptrdiff_t>(1, std::ssize(arguments)));
  ASSIGN_OR_RETURN(auto environment, operations.Environment());
  LaunchRequest request = {.environment = std::move(environment),
                           .credentials = CredentialsOf(syscalls::geteuid()),
                           .forwarded_signals = &signals};
  request.stage = request.credentials.has_value();
  request.argv = std::move(arguments);
  ASSIGN_OR_RETURN(Launched launched, Launch(request, operations));
  ReportCleanup(launched.cleanup);
  return launched.wait_status;
}

}  // namespace dcfs
