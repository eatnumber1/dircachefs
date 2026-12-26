// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/stage.h"

#include <bits/time.h>
#include <bits/types/sigset_t.h>
#include <fcntl.h>
#include <linux/limits.h>
#include <sched.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>

// sigemptyset(3), sigaddset(3), SIG_BLOCK and the SIG* names:
// misc-include-cleaner attributes them to this C header, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header.
#include <signal.h>

// struct timespec: misc-include-cleaner attributes it to this C header.
// NOLINTNEXTLINE(modernize-deprecated-headers): the declaration's header.
#include <time.h>

// WIFEXITED and WEXITSTATUS: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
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
#include "absl/strings/cord.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "dcfs/testonly/files.h"
#include "tools/base/environment.h"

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
  return BackingFstatat(DirFd::kCwd, path, flags);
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
  return BackingMkdirat(DirFd::kCwd, path, mode);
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
      BackingReadlinkat(DirFd::kCwd, path, target.data(), target.size()));
  return std::string(target.data(), size);
}

absl::Status StageOperations::SymLink(std::string_view target,
                                      std::string_view path) const {
  return BackingSymlinkat(target, DirFd::kCwd, path);
}

absl::Status StageOperations::Link(std::string_view from,
                                   std::string_view to) const {
  return BackingLinkat(DirFd::kCwd, from, DirFd::kCwd, to, AT_SYMLINK_FOLLOW);
}

absl::StatusOr<FileDescriptor> StageOperations::Open(std::string_view path,
                                                     int flags,
                                                     mode_t mode) const {
  return BackingOpenat(DirFd::kCwd, path, flags, mode);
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
  return BackingFchmodat(DirFd::kCwd, path, mode, 0);
}

absl::Status StageOperations::Chown(std::string_view path, uid_t uid,
                                    gid_t gid) const {
  return BackingFchownat(DirFd::kCwd, path, uid, gid, AT_SYMLINK_NOFOLLOW);
}

absl::StatusOr<FileDescriptor> StageOperations::OpenDirectory(
    DirFd parent, std::string_view name) const {
  return BackingOpenat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
}

absl::StatusOr<struct stat> StageOperations::StatAt(
    DirFd parent, std::string_view name) const {
  return BackingFstatat(parent, name, AT_SYMLINK_NOFOLLOW);
}

absl::StatusOr<std::vector<std::string>> StageOperations::ListOpen(
    const FileDescriptor &dir) const {
  std::vector<std::string> names;
  // chosen: 32 KiB, room for many entries per getdents64 call; the loop reads
  // to the end, so any size lists the same names.
  constexpr size_t kBufferBytes = 32768;
  absl::FixedArray<char> buf(kBufferBytes);
  ssize_t n = 0;
  do {
    ASSIGN_OR_RETURN(n, BackingGetdents64(dir, buf.data(), buf.size()));
    RETURN_IF_ERROR(ForEachDirentName(
        std::span<const char>(buf).first(static_cast<size_t>(n)),
        [&](std::string_view name) { names.emplace_back(name); }));
  } while (n != 0);
  return names;
}

absl::StatusOr<struct stat> StageOperations::StatOpen(
    const FileDescriptor &dir) const {
  return BackingFstat(dir);
}

absl::Status StageOperations::SetDirectoryMode(const FileDescriptor &dir,
                                               mode_t mode) const {
  return BackingFchmod(dir, mode);
}

absl::Status StageOperations::RemoveAt(DirFd parent, std::string_view name,
                                       int flags) const {
  return BackingUnlinkat(parent, name, flags);
}

absl::StatusOr<absl::flat_hash_map<std::string, std::string>>
StageOperations::Environment() const {
  return ReadEnvironment();
}

absl::Time StageOperations::Now() const {
  // CLOCK_MONOTONIC cannot fail with a valid clock; a time that is only
  // printed is the epoch if it did.
  absl::StatusOr<timespec> now = syscalls::clock_gettime(CLOCK_MONOTONIC);
  LogIfFailed(now, "the time is the epoch");
  return absl::TimeFromTimespec(now.value_or(timespec{}));
}

namespace {

// The `total=` of the line of /proc/pressure/io that starts with `kind`.
std::optional<int64_t> PressureTotal(std::string_view text,
                                     std::string_view kind) {
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (!line.starts_with(absl::StrCat(kind, " "))) continue;
    for (std::string_view word : absl::StrSplit(line, ' ', absl::SkipEmpty())) {
      int64_t total = 0;
      if (word.starts_with("total=") &&
          absl::SimpleAtoi(word.substr(std::string_view("total=").size()),
                           &total)) {
        return total;
      }
    }
  }
  return std::nullopt;
}

}  // namespace

std::optional<IoPressure> ParsePressure(std::string_view text) {
  std::optional<int64_t> some = PressureTotal(text, "some");
  std::optional<int64_t> full = PressureTotal(text, "full");
  if (!some.has_value() || !full.has_value()) return std::nullopt;
  return IoPressure{.some_us = *some, .full_us = *full};
}

namespace {

// The first line of the file at `path`, or "?" if it cannot be read.
std::string FirstLineOf(std::string_view path) {
  absl::StatusOr<std::string> read = ReadFileToString(path);
  LogIfFailed(read, "the host's identity is unknown");
  std::string text = read.value_or("?");
  return text.substr(0, text.find('\n'));
}

}  // namespace

std::string StageOperations::Host() const {
  return absl::StrCat("host ", FirstLineOf("/proc/sys/kernel/hostname"),
                      ", boot ",
                      FirstLineOf("/proc/sys/kernel/random/boot_id"));
}

std::optional<IoPressure> StageOperations::Pressure() const {
  absl::StatusOr<std::string> text = ReadFileToString("/proc/pressure/io");
  // A kernel with no pressure files has none to read: no reading, and no word
  // each time the file is looked at.
  LogIfFailed(OkIfErrno(text.status(), ENOENT), "the I/O pressure is not read");
  return ParsePressure(text.value_or(""));
}

void StageOperations::Say(std::string_view line) const {
  absl::FPrintF(stderr, "%s\n", line);
  static_cast<void>(std::fflush(stderr));
}

absl::StatusOr<ProgramRun> StageOperations::Run(
    std::string_view path, std::span<const std::string> argv,
    const ProgramSetting &setting) const {
  return RunProgram(path, argv, Capture::kNothing, setting);
}

namespace {

// `failure`, with `other` said in its message after `what`, and its code and
// payloads (the errno) kept; `failure` itself when `other` is no error.
absl::Status Joined(const absl::Status &failure, std::string_view what,
                    const absl::Status &other) {
  if (other.ok()) return failure;
  absl::Status both(failure.code(),
                    absl::StrCat(failure, "; ", what, ": ", other));
  failure.ForEachPayload(
      [&both](std::string_view url, const absl::Cord &payload) {
        both.SetPayload(url, payload);
      });
  return both;
}

// `failure`, with what is left of a tree that could not be removed said in its
// message; `failure` itself when the removal went well.
absl::Status WithCleanup(const absl::Status &failure,
                         const absl::Status &cleanup) {
  return Joined(failure, "the staged tree stays", cleanup);
}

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

namespace {

// What the directories of the tree being removed are: on the root's device,
// and owned by the root's owner or the staged user.
struct Own {
  dev_t device;
  uid_t owner;
  std::optional<uid_t> staged = std::nullopt;
};

bool IsOwn(const struct stat &st, const Own &own) {
  return st.st_dev == own.device &&
         (st.st_uid == own.owner || st.st_uid == own.staged);
}

// Removes what the open directory `dir`, which is `name` in `parent`, holds,
// and then it, holding a descriptor of each directory and naming each entry
// only relative to its directory's: no path leads the removal, so an entry
// that a process of the tree's user swaps for a symlink is not followed.
// `depth` is how many directories deep `dir` is.
absl::Status RemoveDirectory(const StageOperations &operations,
                             const FileDescriptor &dir, DirFd parent,
                             std::string_view name, int depth, const Own &own);

// One entry of the directory `dir`: a directory is removed with what it
// holds; anything else, a symlink included, is unlinked.
// NOLINTNEXTLINE(misc-no-recursion): bounded by kMaxRemovalDepth.
absl::Status RemoveEntry(const StageOperations &operations,
                         const FileDescriptor &dir, std::string_view name,
                         int depth, const Own &own) {
  ASSIGN_OR_RETURN(struct stat st, operations.StatAt(dir, name));
  if (!S_ISDIR(st.st_mode)) return operations.RemoveAt(dir, name, 0);
  absl::StatusOr<FileDescriptor> opened = operations.OpenDirectory(dir, name);
  // What was a directory a moment ago is a symlink or a file now (O_DIRECTORY
  // with O_NOFOLLOW refuses either with ENOTDIR): that is what is unlinked.
  if (StatusToErrno(opened.status()) == ENOTDIR) {
    return operations.RemoveAt(dir, name, 0);
  }
  RETURN_IF_ERROR(opened.status());
  // A directory that a process of the user moved in from elsewhere is not the
  // tree's to change or empty.
  ASSIGN_OR_RETURN(struct stat inside, operations.StatOpen(*opened));
  if (!IsOwn(inside, own)) {
    return Refusal(absl::StrCat("the directory ", name,
                                " is not the staged tree's (another device or "
                                "owner) and is left as it is"),
                   "run the test again; a process of the test's user moved it "
                   "into the tree");
  }
  return RemoveDirectory(operations, *opened, dir, name, depth + 1, own);
}

// NOLINTNEXTLINE(misc-no-recursion): bounded by kMaxRemovalDepth.
absl::Status RemoveDirectory(const StageOperations &operations,
                             const FileDescriptor &dir, DirFd parent,
                             std::string_view name, int depth, const Own &own) {
  if (depth > kMaxRemovalDepth) {
    return Refusal(absl::StrCat("a directory is nested more than ",
                                kMaxRemovalDepth, " levels deep"),
                   "keep a test's own files in TEST_TMPDIR, not nested that "
                   "deep in its runfiles");
  }
  // A directory that is not writable cannot lose its entries; one of ours
  // may be made so. A mode that cannot be set is the removal's concern only if
  // the removal then fails: the entries are removable as often as not.
  absl::Status mode = operations.SetDirectoryMode(dir, kOwnerOnlyMode);
  ASSIGN_OR_RETURN(std::vector<std::string> names, operations.ListOpen(dir));
  absl::Status result = absl::OkStatus();
  for (const std::string &entry : names) {
    result.Update(RemoveEntry(operations, dir, entry, depth, own));
  }
  result.Update(operations.RemoveAt(parent, name, AT_REMOVEDIR));
  return result.ok() ? result : Joined(result, "its mode was not set", mode);
}

}  // namespace

absl::Status RemoveTree(std::string_view path,
                        const StageOperations &operations,
                        std::optional<ChildCredentials> staged_user) {
  // The root is opened from a parent that is not the user's, with no symlink
  // followed at its end.
  ASSIGN_OR_RETURN(FileDescriptor root,
                   operations.OpenDirectory(DirFd::kCwd, path));
  ASSIGN_OR_RETURN(struct stat self, operations.StatOpen(root));
  Own own = {.device = self.st_dev, .owner = self.st_uid};
  if (staged_user.has_value()) own.staged = staged_user->uid;
  return RemoveDirectory(operations, root, DirFd::kCwd, path, 1, own);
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
    return WithCleanup(mode, RemoveTree(root, operations));
  }
  return root;
}

// Makes the store and the farm below one root, one directory and file after
// another.
class Stager {
 public:
  Stager(const StageOperations &operations,
         std::optional<ChildCredentials> owner)
      : operations_(operations), owner_(owner) {}

  // A stager whose files are not linked or copied: the farm names each real
  // file of `execroot` as it is below `store`, where a namespace has bound
  // `execroot`; a file elsewhere is named where it is.
  Stager(const StageOperations &operations,
         std::optional<ChildCredentials> owner, std::string_view execroot,
         std::string_view store)
      : operations_(operations),
        owner_(owner),
        is_bound_(true),
        execroot_(execroot),
        store_(store) {}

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
    if (!is_bound_) {
      RETURN_IF_ERROR(operations_.MakeDirectory(store, kDirectoryMode));
    }
    RETURN_IF_ERROR(operations_.MakeDirectory(farm, kDirectoryMode));
    if (owner_.has_value()) {
      RETURN_IF_ERROR(operations_.Chown(farm, owner_->uid, owner_->gid));
    }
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
        Unreachable(StatusToErrno(target.status()))) {
      return Dangling(source, farm);
    }
    RETURN_IF_ERROR(target.status());
    if (S_ISDIR(target->st_mode)) return Directory(source, store, farm);
    if (!S_ISREG(target->st_mode)) {
      return Refusal(absl::StrCat(source, " is neither a file nor a directory"),
                     "leave it out of the test's data");
    }
    if (is_bound_) {
      ASSIGN_OR_RETURN(std::string where, Bound(source, *target));
      return operations_.SymLink(where, farm);
    }
    RETURN_IF_ERROR(File(source, store, *target));
    return operations_.SymLink(store, farm);
  }

  // Where the real file `source` reaches is named in the namespace.
  absl::StatusOr<std::string> Bound(const std::string &source,
                                    const struct stat &stat) {
    ASSIGN_OR_RETURN(std::string real, operations_.RealPath(source));
    ++counts_.bound;
    counts_.bytes += stat.st_size;
    if (real.starts_with(absl::StrCat(execroot_, "/"))) {
      return absl::StrCat(store_,
                          std::string_view(real).substr(execroot_.size()));
    }
    return real;
  }

  // Whether `error` of following a symlink says that its target cannot be
  // reached: gone, through a file, or in a loop. Any other is the launch's.
  static bool Unreachable(int error) {
    return error == ENOENT || error == ENOTDIR || error == ELOOP;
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
    counts_.bytes += stat.st_size;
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
  std::optional<ChildCredentials> owner_;
  // Whether the files are named where a namespace binds the execroot, and
  // the execroot and where it is bound.
  bool is_bound_ = false;
  std::string execroot_ = {};
  std::string store_ = {};
  StageCounts counts_;
  // The directories being staged, so that a symlink back to one is refused.
  std::vector<std::pair<dev_t, ino_t>> ancestors_;
};

}  // namespace

absl::StatusOr<Staged> Stage(std::string_view runfiles, std::string_view parent,
                             const StageOperations &operations,
                             std::optional<ChildCredentials> owner) {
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
    Stager stager(operations, owner);
    staged.runfiles = absl::StrCat(farm_base, output);
    RETURN_IF_ERROR(stager.Directory(real, absl::StrCat(store_base, output),
                                     staged.runfiles));
    staged.counts = stager.counts();
    return absl::OkStatus();
  }();
  if (!built.ok()) {
    return WithCleanup(built, RemoveTree(root, operations, owner));
  }
  return staged;
}

absl::StatusOr<Staged> StageBound(std::string_view runfiles,
                                  std::string_view execroot,
                                  const NamespaceRoot &root,
                                  const StageOperations &operations,
                                  std::optional<ChildCredentials> owner) {
  ASSIGN_OR_RETURN(std::string real, operations.RealPath(runfiles));
  std::string output = OutputPath(real);
  Staged staged = {.root = root.root};
  size_t slash = output.rfind('/');
  std::string_view above = std::string_view(output).substr(0, slash);
  RETURN_IF_ERROR(MakeDirectories(operations, root.root,
                                  absl::StrCat(kSandboxes, kExecroot, above)));
  Stager stager(operations, owner, execroot, root.store);
  staged.runfiles = absl::StrCat(root.root, "/", kSandboxes, kExecroot, output);
  RETURN_IF_ERROR(stager.Directory(real, "", staged.runfiles));
  staged.counts = stager.counts();
  staged.mounted = root;
  return staged;
}

namespace {

// chosen: the map of every id to itself, the whole range the kernel allows
// (what the initial namespace shows), so that a test sees the numbers it would
// see outside.
constexpr std::string_view kIdentityMap = "0 0 4294967295\n";
// The directory of the namespace's roots: a tmpfs of the container, so that
// making and removing one touches no disk.
constexpr std::string_view kNamespaceParent = "/dev/shm";
// The flags of a mount that a bind of it keeps (the kernel refuses a remount
// that clears one of them in a user namespace). Relatime is not among them: a
// remount that names no atime flag keeps the mount's
// (fs/namespace.c:path_mount, Linux v6.18), and ST_RELATIME is another number
// than MS_RELATIME.
constexpr uint64_t kKeptFlags =
    ST_NOSUID | ST_NODEV | ST_NOEXEC | ST_NOATIME | ST_NODIRATIME;

// `status` with the step it was said of, its code kept.
absl::Status OfStep(std::string_view step, const absl::Status &status) {
  if (status.ok()) return status;
  return {status.code(), absl::StrCat(step, ": ", status.ToString())};
}

// What the helper does: waits for the launcher to be in its user namespace,
// then writes the maps of the launcher's pid, which only a process of the
// namespace outside it, with the privilege over it, may.
absl::Status WriteIdentityMaps(pid_t target) {
  DirFd cwd = DirFd::kCwd;
  for (std::string_view name : {"uid_map", "gid_map"}) {
    std::string map = absl::StrCat("/proc/", target, "/", name);
    ASSIGN_OR_RETURN(FileDescriptor fd, BackingOpenat(cwd, map, O_WRONLY));
    ASSIGN_OR_RETURN(size_t wrote, BackingWrite(fd, kIdentityMap.data(),
                                                kIdentityMap.size()));
    if (wrote != kIdentityMap.size()) return InternalErrorBuilder() << "short";
  }
  return absl::OkStatus();
}

// Puts this process in a new user and mount namespace whose ids are its
// own. The helper is forked first, so that it stays outside; it is released by
// an eventfd and waited for, with no time limit on either.
absl::Status UnshareWithMaps() {
  ASSIGN_OR_RETURN(FileDescriptor go, syscalls::eventfd(0));
  pid_t target = syscalls::getpid();
  ASSIGN_OR_RETURN(pid_t helper, syscalls::fork());
  if (helper == 0) {
    // Waits for the launcher, with no limit (the descriptor does not block).
    std::array<syscalls::PollEntry, 1> waiting{{{.fd = go, .events = POLLIN}}};
    absl::Status ready =
        syscalls::poll(waiting, absl::InfiniteDuration()).status();
    absl::Status written = ready.ok() ? WriteIdentityMaps(target) : ready;
    syscalls::_exit(written.ok() ? 0 : 2);
  }
  absl::Status unshared = syscalls::unshare(CLONE_NEWUSER | CLONE_NEWNS);
  // Released whether or not the unshare worked: the helper then fails to write
  // the maps of a process that did not change, and is waited for as well.
  constexpr uint64_t kGo = 1;
  absl::Status released = BackingWrite(go, &kGo, sizeof(kGo)).status();
  // A helper that was not released would wait for ever, so it is ended.
  RETURN_IF_ERROR(released.ok()
                      ? released
                      : Joined(OfStep("release the id-map helper", released),
                               "the id-map helper stays",
                               syscalls::kill(helper, SIGKILL)));
  int wait_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(helper, &wait_status, 0).status());
  RETURN_IF_ERROR(OfStep("unshare", unshared));
  bool mapped = WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0;
  if (!mapped) return PermissionDeniedErrorBuilder() << "id maps not written";
  return absl::OkStatus();
}

// In this process, the namespace: a root in /dev/shm with a tmpfs on it and
// the execroot bound read-only below it.
absl::StatusOr<NamespaceRoot> BuildNamespace(const StageOperations &operations,
                                             std::string_view execroot) {
  RETURN_IF_ERROR(UnshareWithMaps());
  // Nothing of what is mounted here reaches the container's own mounts.
  RETURN_IF_ERROR(OfStep(
      "make mounts private",
      BackingMount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr)));
  absl::StatusOr<std::string> root = MakeRoot(operations, kNamespaceParent);
  RETURN_IF_ERROR(OfStep("make a root in /dev/shm", root.status()));
  NamespaceRoot made = {.root = *root,
                        .store = absl::StrCat(*root, "/", kExecroot)};
  made.store.pop_back();
  auto undone = [&](const absl::Status &failure) {
    return WithCleanup(failure, operations.LeaveNamespace(made));
  };  // a step below failed: the namespace is left
  absl::Status mounted = BackingMount("tmpfs", made.root, "tmpfs",
                                      MS_NOSUID | MS_NODEV, "mode=0755");
  if (!mounted.ok()) return undone(OfStep("mount a tmpfs", mounted));
  absl::Status dirs = MakeDirectories(operations, made.root, kExecroot);
  if (!dirs.ok()) return undone(OfStep("make the store's directory", dirs));
  std::string source(execroot);
  absl::StatusOr<FileDescriptor> opened =
      BackingOpenat(DirFd::kCwd, source, O_RDONLY | O_DIRECTORY);
  if (!opened.ok()) return undone(OfStep("open the execroot", opened.status()));
  absl::StatusOr<struct statvfs> vfs = BackingFstatvfs(*opened);
  if (!vfs.ok()) return undone(OfStep("statvfs of the execroot", vfs.status()));
  absl::Status bound =
      BackingMount(source.c_str(), made.store, nullptr, MS_BIND, nullptr);
  if (!bound.ok()) return undone(OfStep("bind the execroot", bound));
  absl::Status read_only = BackingMount(
      nullptr, made.store, nullptr,
      MS_REMOUNT | MS_BIND | MS_RDONLY | MS_NOSUID | (vfs->f_flag & kKeptFlags),
      nullptr);
  if (!read_only.ok()) return undone(OfStep("remount read-only", read_only));
  return made;
}

// Whether a namespace can be had, found out in a child that ends: the
// launcher itself is not changed, for one that cannot be mapped is left with
// no usable user.
absl::Status TryNamespace(const StageOperations &operations,
                          std::string_view execroot) {
  ASSIGN_OR_RETURN(auto sockets, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSIGN_OR_RETURN(pid_t child, syscalls::fork());
  if (child == 0) {
    absl::StatusOr<NamespaceRoot> made = BuildNamespace(operations, execroot);
    absl::Status result = made.status();
    if (made.ok()) result = operations.LeaveNamespace(*made);
    if (!result.ok()) {
      std::string text = result.ToString();
      LogIfFailed(BackingWrite(sockets.second, text.data(), text.size()),
                  "the failure of the namespace is not told to the launcher");
    }
    syscalls::_exit(result.ok() ? 0 : 1);
  }
  LogIfFailed(sockets.second.Close(),
              "the child's end of the socket is not closed");
  int wait_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(child, &wait_status, 0).status());
  if (WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0) {
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(std::string text, ReadAll(sockets.first));
  if (text.empty()) text = "the trial child ended with no word";
  return PermissionDeniedErrorBuilder() << text;
}

}  // namespace

absl::StatusOr<NamespaceRoot> StageOperations::EnterNamespace(
    std::string_view execroot) const {
  RETURN_IF_ERROR(TryNamespace(*this, execroot));
  return BuildNamespace(*this, execroot);
}

absl::Status StageOperations::LeaveNamespace(const NamespaceRoot &root) const {
  absl::Status result = BackingUmount2(root.store, MNT_DETACH);
  // Anything of the test left in the namespace keeps what it holds, as it
  // does on the disk; the mounts are gone from the tree at once.
  result.Update(BackingUmount2(root.root, MNT_DETACH));
  result.Update(RemoveAt(DirFd::kCwd, root.root, AT_REMOVEDIR));
  return result;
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

// The lines the launcher says on its way, each with the milliseconds since the
// launch began (printed, and deciding nothing).
class Narrator {
 public:
  explicit Narrator(const StageOperations &operations)
      : operations_(operations),
        began_(operations.Now()),
        pressure_(operations.Pressure()) {}

  // Each line also says, where /proc/pressure/io can be read, how long the
  // container's processes stalled on I/O since the line before.
  void Say(std::string_view what) {
    std::optional<IoPressure> now = operations_.Pressure();
    std::string stall;
    if (now.has_value() && pressure_.has_value()) {
      stall =
          absl::StrCat(" [io stall: some ", now->some_us - pressure_->some_us,
                       " us, full ", now->full_us - pressure_->full_us, " us]");
    }
    pressure_ = now;
    operations_.Say(absl::StrCat(
        "stage: +", absl::ToInt64Milliseconds(operations_.Now() - began_),
        " ms: ", what, stall));
  }

 private:
  const StageOperations &operations_;
  absl::Time began_;
  std::optional<IoPressure> pressure_;
};

// The test, run in the tree `staged` of the runfiles `real`, as `request` says.
absl::StatusOr<int> RunStaged(const StageOperations &operations,
                              const LaunchRequest &request,
                              const Staged &staged, std::string_view real,
                              std::string_view workspace, Narrator &narrator) {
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
  const StageCounts &counts = staged.counts;
  narrator.Say(absl::StrCat(
      "staged ", counts.linked + counts.copied + counts.bound, " files (",
      counts.linked, " linked, ", counts.copied, " copied, ", counts.bound,
      " bound), ", counts.symlinks, " symlinks, ", counts.bytes, " bytes",
      staged.why_not.empty()
          ? ""
          : absl::StrCat(" on disk, no namespace: ", staged.why_not),
      "; starting ", argv.front()));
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

namespace {

// The tree for `request`: a root launcher stages in a namespace, with no file
// of the disk made or removed; one that cannot, or is not root, stages on the
// disk (and says why a root launcher did).
absl::StatusOr<Staged> StageTree(const StageOperations &operations,
                                 const LaunchRequest &request,
                                 const std::string &real) {
  std::string why_not;
  if (request.credentials.has_value()) {
    size_t at = real.find(kOutputRoot);
    if (at == std::string::npos) {
      why_not = "the runfiles are not below a bazel-out directory";
    } else {
      std::string_view execroot = std::string_view(real).substr(0, at);
      absl::StatusOr<NamespaceRoot> entered =
          operations.EnterNamespace(execroot);
      if (entered.ok()) {
        absl::StatusOr<Staged> bound = StageBound(
            real, execroot, *entered, operations, request.credentials);
        if (bound.ok()) return bound;
        return WithCleanup(bound.status(), operations.LeaveNamespace(*entered));
      }
      why_not = entered.status().ToString();
    }
  }
  ASSIGN_OR_RETURN(std::string parent,
                   StagingParent(operations, request.environment, real));
  ASSIGN_OR_RETURN(Staged staged,
                   Stage(real, parent, operations, request.credentials));
  staged.why_not = why_not;
  return staged;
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
  // Said before any step, so that a launch that stops in one has a last line.
  Narrator narrator(operations);
  narrator.Say(absl::StrCat("staging ", *srcdir, " on ", operations.Host()));
  ASSIGN_OR_RETURN(std::string real, operations.RealPath(*srcdir));
  if (request.credentials.has_value()) {
    RETURN_IF_ERROR(MakeWritableForTest(operations, request.environment,
                                        *request.credentials));
  }
  ASSIGN_OR_RETURN(Staged staged, StageTree(operations, request, real));
  absl::StatusOr<int> status =
      RunStaged(operations, request, staged, real, *workspace, narrator);
  narrator.Say(status.ok()
                   ? absl::StrCat("the test ended, wait status ", *status)
                   : "the test did not run");
  absl::Status cleanup =
      staged.mounted.has_value()
          ? operations.LeaveNamespace(*staged.mounted)
          : RemoveTree(staged.root, operations, request.credentials);
  narrator.Say(cleanup.ok() ? "removed the staged tree"
                            : absl::StrCat("the staged tree stays: ",
                                           cleanup.ToString()));
  if (!status.ok()) return WithCleanup(status.status(), cleanup);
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
  LogIfFailed(syscalls::pthread_sigmask(SIG_BLOCK, set),
              "the signals are not held for the test");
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
