// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stages a test's runfiles the way CI's processwrapper-sandbox does, and runs
// the test there as CI's user (tools/README.md, "stage"). The tree is built
// from hard links of the executor's own files, so no data is copied.
#ifndef DCFS_TOOLS_STAGE_H_
#define DCFS_TOOLS_STAGE_H_

#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"

namespace dcfs {

// The directory that holds Bazel's output base on a GitHub runner, and the
// hex digits of the output base's own name: CI's staged paths start with
// these, so a path made here is as long as CI's when its root is the same
// length.
inline constexpr std::string_view kCiOutputBases =
    "/home/runner/.cache/bazel/_bazel_runner/";
// chosen: Bazel names an output base by the 32 hex digits of an MD5.
inline constexpr size_t kCiOutputBaseHexBytes = 32;
inline constexpr size_t kCiRootBytes =
    kCiOutputBases.size() + kCiOutputBaseHexBytes;

// How deep RemoveTree goes: a tree nested further than this stays.
// chosen: far deeper than any tree staged here (about thirty levels).
inline constexpr int kMaxRemovalDepth = 256;

// The user a GitHub runner's tests run as, with the group of the same number.
// Not 65534: that is NFS's squashed "nobody", and a test that checks a file is
// "owned by nobody" would then pass for the wrong reason.
inline constexpr ChildCredentials kCiUser = {.uid = 1001, .gid = 1001};

// The variable the launcher sets for a test it staged, so that a test can tell
// the launcher's tree from CI's own.
inline constexpr std::string_view kStagedVariable = "DCFS_STAGED";

// A staging root in a private user and mount namespace of the launcher: a
// tmpfs at `root`, the executor's execroot bound read-only at `store` below it
// (CI's execroot/_main), so that no file of the disk is made or removed.
struct NamespaceRoot {
  std::string root;
  std::string store;
};

// The microseconds that processes stalled on I/O, as the totals of the "some"
// and "full" lines of /proc/pressure/io say.
struct IoPressure {
  int64_t some_us;
  int64_t full_us;
};

// The totals in the text of /proc/pressure/io; none if it is not that text.
std::optional<IoPressure> ParsePressure(std::string_view text);

// What Stage and Launch do to the file system and to processes, one thin step
// each, replaceable by a test's fake (a subclass that delegates to this one
// and fails the step it is told to). A step that fails hands the file to the
// next: a link that fails is copied. The defaults are the system's own.
class StageOperations {
 public:
  StageOperations() = default;
  StageOperations(const StageOperations &) = delete;
  StageOperations &operator=(const StageOperations &) = delete;
  StageOperations(StageOperations &&) = delete;
  StageOperations &operator=(StageOperations &&) = delete;
  virtual ~StageOperations() = default;

  // fstatat(2) of `path`, with `flags` (AT_SYMLINK_NOFOLLOW or none).
  virtual absl::StatusOr<struct stat> Stat(std::string_view path,
                                           int flags) const;
  // realpath(3).
  virtual absl::StatusOr<std::string> RealPath(std::string_view path) const;
  // mkdtemp(3): a new directory by `pattern`, which ends in XXXXXX; its name.
  virtual absl::StatusOr<std::string> MakeTemporaryDirectory(
      std::string_view pattern) const;
  // mkdirat(2), of mode `mode`.
  virtual absl::Status MakeDirectory(std::string_view path, mode_t mode) const;
  // The names in a directory, without "." and "..".
  virtual absl::StatusOr<std::vector<std::string>> List(
      std::string_view path) const;
  // What the removal of a tree does, one thin step each, never by a path that
  // a process of the tree's user could have made lead elsewhere: the
  // directory `name` of `parent` opened with no symlink followed at its end
  // (openat(2), O_NOFOLLOW); fstatat(2) of `name` in `parent`, symlinks not
  // followed; the names in an open directory; fchmod(2) of one; unlinkat(2)
  // of `name` in `parent`, with `flags` (AT_REMOVEDIR or none).
  virtual absl::StatusOr<FileDescriptor> OpenDirectory(
      DirFd parent, std::string_view name) const;
  virtual absl::StatusOr<struct stat> StatAt(DirFd parent,
                                             std::string_view name) const;
  // fstat(2) of an open directory.
  virtual absl::StatusOr<struct stat> StatOpen(const FileDescriptor &dir) const;
  virtual absl::StatusOr<std::vector<std::string>> ListOpen(
      const FileDescriptor &dir) const;
  virtual absl::Status SetDirectoryMode(const FileDescriptor &dir,
                                        mode_t mode) const;
  virtual absl::Status RemoveAt(DirFd parent, std::string_view name,
                                int flags) const;
  // readlinkat(2): where the symlink `path` points.
  virtual absl::StatusOr<std::string> ReadLink(std::string_view path) const;
  // symlinkat(2): a symlink at `path` to `target`.
  virtual absl::Status SymLink(std::string_view target,
                               std::string_view path) const;
  // A hard link at `to` of the file `from` (symlinks followed): linkat(2).
  virtual absl::Status Link(std::string_view from, std::string_view to) const;
  // openat(2).
  virtual absl::StatusOr<FileDescriptor> Open(std::string_view path, int flags,
                                              mode_t mode) const;
  // The contents of `from` copied to the new, empty file `to`.
  virtual absl::Status Copy(const FileDescriptor &from,
                            const FileDescriptor &to) const;
  // fchmod(2) of an open file, and fchmodat(2) of a path.
  virtual absl::Status SetMode(const FileDescriptor &file, mode_t mode) const;
  virtual absl::Status SetModeOf(std::string_view path, mode_t mode) const;
  // The owner of `path` made `uid` and `gid`: fchownat(2).
  virtual absl::Status Chown(std::string_view path, uid_t uid, gid_t gid) const;
  // This process's own environment (tools/base/environment.h).
  virtual absl::StatusOr<absl::flat_hash_map<std::string, std::string>>
  Environment() const;
  // Puts the launcher in a user namespace that maps every id to itself (the
  // test's user and its groups keep their numbers; setgroups stays allowed)
  // and a private mount namespace, and makes there a root (a directory of
  // /dev/shm as long as CI's, with a tmpfs on it) that holds the directory
  // `execroot` bound read-only and nosuid at its execroot/_main. It first
  // does all that in a child that ends, so that a launcher that cannot (no
  // user namespaces, no mounts) is not left in a namespace with no usable
  // user: the error then names the step and its errno and the launcher is as
  // it was.
  virtual absl::StatusOr<NamespaceRoot> EnterNamespace(
      std::string_view execroot) const;
  // Detaches the two mounts of `root` and removes its directory.
  virtual absl::Status LeaveNamespace(const NamespaceRoot &root) const;
  // The time now, for the milliseconds a line says: it is only ever printed.
  virtual absl::Time Now() const;
  // Which machine this is, as "host NAME, boot ID": the node name and the
  // boot id of the kernel, which every container of one machine shares, so
  // that a stall can be put down to a machine. "?" for what cannot be read.
  virtual std::string Host() const;
  // /proc/pressure/io, as far as the kernel and the container let it be read.
  virtual std::optional<IoPressure> Pressure() const;
  // One line on standard error, flushed, ending in a newline: what the
  // launcher says it is doing, so that a run that stops has a last line.
  virtual void Say(std::string_view line) const;
  // RunProgram (subprocess.h).
  virtual absl::StatusOr<ProgramRun> Run(std::string_view path,
                                         std::span<const std::string> argv,
                                         const ProgramSetting &setting) const;
};

// How many files went each way.
struct StageCounts {
  int linked = 0;
  int copied = 0;
  int bound = 0;     // reached through a bind mount (a namespace's store)
  int symlinks = 0;  // dangling ones, kept as they were
  // The size of the files linked or copied, which the staging gives the test
  // to read.
  off_t bytes = 0;
};

// A staged tree: `root` holds all of it; `runfiles` is the tree a test sees.
// `mounted` is set when `root` is a tmpfs of a namespace (it is left, not
// removed), `why_not` says why a launch that could have used one did not.
struct Staged {
  std::string root;
  std::string runfiles = {};
  StageCounts counts = {};
  std::optional<NamespaceRoot> mounted = std::nullopt;
  std::string why_not = {};
};

// Builds, below a new directory in `parent` (an absolute path), the store
// (hard links of the files of `runfiles`, else read-only copies) and the farm
// (an absolute symlink to each file of the store, as the sandbox has), and
// returns the farm's runfiles directory. A symlink to a directory is a
// directory of the farm; a dangling one stays a symlink. The root's name is as
// long as CI's when `parent` is short enough. A tree that cannot be built is
// removed again. With an `owner`, each directory of the farm is made its own,
// as CI's sandbox has it. Stricter than CI on purpose: a source file is
// read-only too (README.md, "stage").
absl::StatusOr<Staged> Stage(
    std::string_view runfiles, std::string_view parent,
    const StageOperations &operations,
    std::optional<ChildCredentials> owner = std::nullopt);

// As Stage, in the namespace `root` of EnterNamespace: no store is made; the
// farm (below `root.root`) names each file of `runfiles` as the real file it
// reaches, below `root.store` where it is in `execroot` (which `root` binds
// there). The tree is left to LeaveNamespace.
absl::StatusOr<Staged> StageBound(
    std::string_view runfiles, std::string_view execroot,
    const NamespaceRoot &root, const StageOperations &operations,
    std::optional<ChildCredentials> owner = std::nullopt);

// Removes `path` and all below it, directories that are not writable included.
// It works by descriptors: a directory that is replaced by a symlink while it
// is removed is not followed, and its symlink is what goes. A tree nested more
// than kMaxRemovalDepth levels stays, with the error that says so. A directory
// below it that is on another device than the root, or owned by neither the
// root's owner nor `staged_user`, was put there from outside (by a rename of a
// process of the user's): it is left as it is, with an error that says so.
absl::Status RemoveTree(
    std::string_view path, const StageOperations &operations,
    std::optional<ChildCredentials> staged_user = std::nullopt);

// The user to run a staged test as when the launcher is run by `euid`: CI's
// user (kCiUser) when it is root and so may become it; else none, and the
// launcher runs the test as it is, unstaged.
std::optional<ChildCredentials> CredentialsOf(uid_t euid);

// A test to launch: its arguments, the environment it was started with, and
// what the launcher can do for it.
struct LaunchRequest {
  // The test's path (as Bazel gives it, relative to its runfiles directory or
  // absolute) and its arguments.
  std::vector<std::string> argv = {};
  absl::flat_hash_map<std::string, std::string> environment = {};
  // Whether to stage and run in the staged tree; if not, the test just runs.
  bool stage = false;
  // The user to run the staged test as, which the caller must be privileged
  // for; none runs it as the caller.
  std::optional<ChildCredentials> credentials = std::nullopt;
  // Signals to forward to the test (subprocess.h).
  const FileDescriptor *forwarded_signals = nullptr;
};

// What a launch gave: the test's wait status, and whether the staged tree was
// removed again (an error says what was not; the test's own status is the
// launch's, and a tree that stays is the report's to make).
struct Launched {
  int wait_status = 0;
  absl::Status cleanup;
};

// Runs the test after it has staged what `request.stage` asks for, and removes
// the tree again. An error names what cannot be done and what to do, "WHAT;
// fix: FIX; see RULE".
absl::StatusOr<Launched> Launch(const LaunchRequest &request,
                                const StageOperations &operations);

// The arguments in the NUL-separated file at `path` (each ends with a NUL, as
// /proc/self/cmdline's do): an empty one among them is an argument.
absl::StatusOr<std::vector<std::string>> ReadArguments(std::string_view path);

// Says on standard error that the tree of a launch was not removed, if it was
// not.
void ReportCleanup(const absl::Status &cleanup);

// The launcher (tools/stage_main.cc) without its exit: reads its arguments
// (the first is the launcher itself) from the NUL-separated file
// `arguments_path`, which is /proc/self/cmdline for the launcher (no argv: the
// style checks refuse a char pointer), and launches the test as `CredentialsOf`
// says. Returns the test's wait status. Blocks signals of the calling thread
// for good: a process that is the launcher only.
absl::StatusOr<int> RunLauncher(std::string_view arguments_path,
                                const StageOperations &operations);

}  // namespace dcfs

#endif  // DCFS_TOOLS_STAGE_H_
