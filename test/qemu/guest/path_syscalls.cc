// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/path_syscalls.h"

#include <array>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/status.h"

namespace dcfs {
namespace {

// No directory argument: the path is resolved from the current directory, or
// from / if it is absolute.
constexpr int kNoDirectory = -1;

// Where a syscall's path is among its arguments (counted from 0), and the
// directory argument it is resolved from, if any.
struct PathArgument {
  int directory;
  int path;
};

struct PathSyscall {
  std::string_view name;
  std::array<std::optional<PathArgument>, 2> paths;
};

constexpr std::optional<PathArgument> At(int directory, int path) {
  return PathArgument{.directory = directory, .path = path};
}

constexpr std::optional<PathArgument> Path(int path) {
  return PathArgument{.directory = kNoDirectory, .path = path};
}

constexpr PathSyscall Syscall(std::string_view name,
                              std::optional<PathArgument> first,
                              std::optional<PathArgument> second = {}) {
  return PathSyscall{.name = name, .paths = {first, second}};
}

// The x86-64 syscalls of strace's %file class (strace(1), -e trace=%file:
// the syscalls that take a file name; strace's linux/x86_64/syscallent.h
// marks them TF) and where their paths are (each one's man page, SYNOPSIS).
// A path argument that is not resolved is left out: symlink's and symlinkat's
// target, which is stored as it is, and mount's source, which FUSE's
// mount(2) takes as a name (fuse_kern_mount in libfuse's lib/mount.c).
constexpr PathSyscall kPathArguments[] = {
    Syscall("open", Path(0)),
    Syscall("creat", Path(0)),
    Syscall("stat", Path(0)),
    Syscall("lstat", Path(0)),
    Syscall("access", Path(0)),
    Syscall("execve", Path(0)),
    Syscall("truncate", Path(0)),
    Syscall("chdir", Path(0)),
    Syscall("chroot", Path(0)),
    Syscall("mkdir", Path(0)),
    Syscall("rmdir", Path(0)),
    Syscall("unlink", Path(0)),
    Syscall("readlink", Path(0)),
    Syscall("chmod", Path(0)),
    Syscall("chown", Path(0)),
    Syscall("lchown", Path(0)),
    Syscall("utime", Path(0)),
    Syscall("utimes", Path(0)),
    Syscall("mknod", Path(0)),
    Syscall("uselib", Path(0)),
    Syscall("statfs", Path(0)),
    Syscall("acct", Path(0)),
    Syscall("swapon", Path(0)),
    Syscall("swapoff", Path(0)),
    Syscall("setxattr", Path(0)),
    Syscall("lsetxattr", Path(0)),
    Syscall("getxattr", Path(0)),
    Syscall("lgetxattr", Path(0)),
    Syscall("listxattr", Path(0)),
    Syscall("llistxattr", Path(0)),
    Syscall("removexattr", Path(0)),
    Syscall("lremovexattr", Path(0)),
    Syscall("umount2", Path(0)),
    Syscall("rename", Path(0), Path(1)),
    Syscall("link", Path(0), Path(1)),
    Syscall("pivot_root", Path(0), Path(1)),
    Syscall("symlink", Path(1)),
    Syscall("mount", Path(1)),
    Syscall("quotactl", Path(1)),
    Syscall("inotify_add_watch", Path(1)),
    Syscall("openat", At(0, 1)),
    Syscall("openat2", At(0, 1)),
    Syscall("mkdirat", At(0, 1)),
    Syscall("mknodat", At(0, 1)),
    Syscall("fchownat", At(0, 1)),
    Syscall("futimesat", At(0, 1)),
    Syscall("newfstatat", At(0, 1)),
    Syscall("unlinkat", At(0, 1)),
    Syscall("readlinkat", At(0, 1)),
    Syscall("fchmodat", At(0, 1)),
    Syscall("fchmodat2", At(0, 1)),
    Syscall("faccessat", At(0, 1)),
    Syscall("faccessat2", At(0, 1)),
    Syscall("utimensat", At(0, 1)),
    Syscall("name_to_handle_at", At(0, 1)),
    Syscall("execveat", At(0, 1)),
    Syscall("statx", At(0, 1)),
    Syscall("open_tree", At(0, 1)),
    Syscall("fspick", At(0, 1)),
    Syscall("mount_setattr", At(0, 1)),
    Syscall("setxattrat", At(0, 1)),
    Syscall("getxattrat", At(0, 1)),
    Syscall("listxattrat", At(0, 1)),
    Syscall("removexattrat", At(0, 1)),
    Syscall("symlinkat", At(1, 2)),
    Syscall("fanotify_mark", At(3, 4)),
    Syscall("renameat", At(0, 1), At(2, 3)),
    Syscall("renameat2", At(0, 1), At(2, 3)),
    Syscall("linkat", At(0, 1), At(2, 3)),
    Syscall("move_mount", At(0, 1), At(2, 3)),
};

// The socket calls that take an address (each one's man page, SYNOPSIS),
// which for AF_UNIX may be a path: unix(7), a pathname socket's sun_path is
// resolved as a file name is. strace prints such an address as
// sun_path="PATH"; an abstract one as sun_path=@"NAME", and an unnamed one
// without sun_path: neither is a path.
constexpr std::string_view kAddressCalls[] = {"connect", "bind", "sendto",
                                              "sendmsg", "sendmmsg"};

// One syscall line of the log, its pid prefix ("123 " or "[pid 123] ") and
// strace's own lines ("--- SIG...", "+++ exited ...") taken off: the name and
// the text after its "(". A "<... name resumed>" line is the end of a call
// whose start was printed before it with its arguments, so it is none.
struct Call {
  std::string_view name;
  std::string_view arguments;
};

std::optional<Call> ParseCall(std::string_view line) {
  if (absl::ConsumePrefix(&line, "[pid ")) {
    line = line.substr(line.find(']') + 1);
  } else {
    size_t digits = 0;
    while (digits < line.size() && absl::ascii_isdigit(line[digits])) {
      ++digits;
    }
    line.remove_prefix(digits);
  }
  line = absl::StripLeadingAsciiWhitespace(line);
  if (line.starts_with("<...") || line.starts_with("---") ||
      line.starts_with("+++")) {
    return std::nullopt;
  }
  size_t open = line.find('(');
  if (open == std::string_view::npos || open == 0) return std::nullopt;
  return Call{.name = line.substr(0, open), .arguments = line.substr(open + 1)};
}

// Inside a quoted string at `i`: where the scan goes on from (past an escaped
// byte), with `quoted` cleared at the closing quote.
size_t SkipInString(std::string_view text, size_t i, bool &quoted) {
  if (text[i] == '\\') return i + 1;
  if (text[i] == '"') quoted = false;
  return i;
}

// The last argument of an unfinished call, which "<unfinished ...>" ends.
std::string_view UnfinishedLastArgument(std::string_view rest) {
  return absl::StripAsciiWhitespace(rest.substr(0, rest.find("<unfinished")));
}

// The top-level arguments of a call as strace prints them: split at the
// commas outside quotes and brackets; a quoted string keeps its quotes.
std::vector<std::string_view> SplitArguments(std::string_view text) {
  std::vector<std::string_view> arguments;
  int depth = 0;
  bool quoted = false;
  size_t start = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    char c = text[i];
    if (quoted) {
      i = SkipInString(text, i, quoted);
      continue;
    }
    if (c == '"') {
      quoted = true;
    } else if (c == '(' || c == '[' || c == '{') {
      ++depth;
    } else if (c == ']' || c == '}') {
      --depth;
    } else if (c == ')') {
      if (depth == 0) {
        arguments.push_back(
            absl::StripAsciiWhitespace(text.substr(start, i - start)));
        return arguments;
      }
      --depth;
    } else if (c == ',' && depth == 0) {
      arguments.push_back(
          absl::StripAsciiWhitespace(text.substr(start, i - start)));
      start = i + 1;
    }
  }
  arguments.push_back(UnfinishedLastArgument(text.substr(start)));
  return arguments;
}

// The path a quoted argument names, as strace escapes it (an escape is left
// as it is: only the first byte and the /proc/self/fd/N shape are read). No
// value for an argument that is not a string (NULL, or an address).
std::optional<std::string_view> Unquoted(std::string_view argument) {
  if (argument.size() < 2 || argument.front() != '"') return std::nullopt;
  argument.remove_prefix(1);
  size_t close = argument.rfind('"');
  if (close == std::string_view::npos) return std::nullopt;
  return argument.substr(0, close);
}

// /proc/self/fd/N: the rule's item 5 (a descriptor's magic link).
bool IsProcSelfFd(std::string_view path) {
  if (!absl::ConsumePrefix(&path, "/proc/self/fd/") || path.empty()) {
    return false;
  }
  return absl::c_all_of(path, [](char c) { return absl::ascii_isdigit(c); });
}

// Whether the call's path argument `where` resolves from the current
// directory or from /, and is not a path the rule allows.
bool ResolvesFromCwdOrRoot(const std::vector<std::string_view> &arguments,
                           const PathArgument &where) {
  if (static_cast<size_t>(where.path) >= arguments.size()) return false;
  std::optional<std::string_view> path = Unquoted(arguments[where.path]);
  if (!path.has_value() || path->empty()) return false;
  if (IsProcSelfFd(*path)) return false;
  if (path->front() == '/') return true;
  if (where.directory == kNoDirectory) return true;
  return static_cast<size_t>(where.directory) < arguments.size() &&
         arguments[where.directory] == "AT_FDCWD";
}

// Whether a mount(2) with `arguments` changes only the propagation of
// mounts that exist: its flags are one propagation type, with MS_REC or not
// (mount(2), "Changing the propagation type of an existing mount"), as
// backing::CloneSource's in a mount namespace of its own. It mounts nothing.
bool ChangesPropagationOnly(std::string_view arguments) {
  // mount(2)'s fourth argument, its flags.
  constexpr size_t kFlags = 3;
  std::vector<std::string_view> a = absl::StrSplit(arguments, ", ");
  if (a.size() <= kFlags) return false;
  int types = 0;
  for (std::string_view flag : absl::StrSplit(a[kFlags], '|')) {
    if (flag == "MS_PRIVATE" || flag == "MS_SHARED" || flag == "MS_SLAVE" ||
        flag == "MS_UNBINDABLE") {
      ++types;
    } else if (flag != "MS_REC") {
      return false;
    }
  }
  return types == 1;
}

// A mount(2) or move_mount(2) that returned 0 and mounted something: the
// mount is up from here.
bool IsSuccessfulMount(std::string_view line) {
  std::optional<Call> call = ParseCall(line);
  bool resumed = absl::StrContains(line, "<... mount resumed>") ||
                 absl::StrContains(line, "<... move_mount resumed>");
  bool mount =
      resumed ||
      (call.has_value() &&
       (call->name == "move_mount" ||
        (call->name == "mount" && !ChangesPropagationOnly(call->arguments))) &&
       !absl::StrContains(line, "<unfinished"));
  return mount &&
         absl::EndsWith(absl::StripTrailingAsciiWhitespace(line), "= 0");
}

// Whether any AF_UNIX address in `arguments` is a path: a sun_path="..."
// that is not empty (an unnamed address). Each is looked at: sendmmsg's
// can hold several. An abstract one prints as sun_path=@"...".
bool HasUnixPath(std::string_view arguments) {
  constexpr std::string_view kPath = "sun_path=\"";
  for (size_t at = arguments.find(kPath); at != std::string_view::npos;
       at = arguments.find(kPath, at + kPath.size())) {
    std::string_view rest = arguments.substr(at + kPath.size());
    if (!rest.empty() && rest.front() != '"') return true;
  }
  return false;
}

}  // namespace

absl::StatusOr<std::vector<std::string>> PathUsesAfterMount(
    std::string_view log) {
  std::vector<std::string_view> lines = absl::StrSplit(log, '\n');
  auto mounted = absl::c_find_if(lines, IsSuccessfulMount);
  if (mounted == lines.end()) {
    return FailedPreconditionErrorBuilder()
           << "the strace log has no mount(2) that returned 0, so nothing of "
              "the mounted daemon was seen";
  }
  std::vector<std::string> uses;
  for (auto it = mounted + 1; it != lines.end(); ++it) {
    std::optional<Call> call = ParseCall(*it);
    if (!call.has_value()) continue;
    if (absl::c_linear_search(kAddressCalls, call->name)) {
      if (HasUnixPath(call->arguments)) uses.emplace_back(*it);
      continue;
    }
    const PathSyscall *known = absl::c_find_if(
        kPathArguments,
        [&call](const PathSyscall &s) { return s.name == call->name; });
    if (known == std::end(kPathArguments)) {
      return InternalErrorBuilder()
             << "strace traced " << call->name
             << ", a syscall of its %file class that kPathArguments does not "
                "place the paths of: "
             << *it;
    }
    std::vector<std::string_view> arguments = SplitArguments(call->arguments);
    if (absl::c_any_of(known->paths, [&arguments](const auto &where) {
          return where.has_value() && ResolvesFromCwdOrRoot(arguments, *where);
        })) {
      uses.emplace_back(*it);
    }
  }
  return uses;
}

namespace {

// `text` with each run of digits written as one '#'.
std::string DigitsAsHash(std::string_view text) {
  std::string hashed;
  for (size_t i = 0; i < text.size(); ++i) {
    if (!absl::ascii_isdigit(text[i])) {
      hashed.push_back(text[i]);
      continue;
    }
    hashed.push_back('#');
    while (i + 1 < text.size() && absl::ascii_isdigit(text[i + 1])) ++i;
  }
  return hashed;
}

// Marks in `seen` the rows of `known` that `call` matches: its syscall, and
// its arguments, digits as '#', hold the row's quoted path. Whether any did.
bool MarkMatches(const Call &call, std::span<const KnownFinding> known,
                 std::vector<bool> &seen) {
  std::string hashed = DigitsAsHash(call.arguments);
  bool matched = false;
  for (size_t k = 0; k < known.size(); ++k) {
    if (call.name == known[k].syscall &&
        absl::StrContains(hashed, absl::StrCat("\"", known[k].path, "\""))) {
      seen[k] = true;
      matched = true;
    }
  }
  return matched;
}

}  // namespace

namespace {

// The quoted path of argument `i` of `arguments`, or "" if there is none.
std::string_view PathArgumentAt(const std::vector<std::string_view> &arguments,
                                size_t i) {
  if (i >= arguments.size()) return "";
  return Unquoted(arguments[i]).value_or("");
}

// Whether `path` names a directory above `mountpoint`, not / itself.
bool IsProperAncestor(std::string_view path, std::string_view mountpoint) {
  return path.size() > 1 && path.front() == '/' &&
         absl::StartsWith(mountpoint, absl::StrCat(path, "/"));
}

// Whether `arguments`, as strace prints them (a path with its quotes), are
// `want`, one for one; "*" stands for any one argument.
bool ArgumentsAre(const std::vector<std::string_view> &arguments,
                  std::initializer_list<std::string_view> want) {
  return absl::c_equal(want, arguments,
                       [](std::string_view w, std::string_view a) {
                         return w == "*" || w == a;
                       });
}

// The strings of an argv as strace prints it, ["a", "b"], each with its
// quotes (and a "..." strace added after one it cut).
std::vector<std::string_view> ArgvOf(std::string_view printed) {
  if (!absl::ConsumePrefix(&printed, "[") ||
      !absl::ConsumeSuffix(&printed, "]")) {
    return {};
  }
  return SplitArguments(printed);
}

// Whether `call` is one of libfuse's mtab calls (WithoutLibfuseMtab).
bool IsLibfuseMtab(const Call &call, std::string_view mountpoint) {
  std::vector<std::string_view> a = SplitArguments(call.arguments);
  if (call.name == "newfstatat") {
    return ArgumentsAre(
        a, {"AT_FDCWD", R"("/etc/mtab")", "*", "AT_SYMLINK_NOFOLLOW"});
  }
  if (call.name == "access") {
    return ArgumentsAre(a, {R"("/etc/mtab")", "W_OK"}) ||
           ArgumentsAre(a, {R"("/run/mount/utab")", "F_OK"});
  }
  if (call.name == "faccessat") {
    return ArgumentsAre(a, {"AT_FDCWD", R"("/etc/mtab")", "W_OK"}) ||
           ArgumentsAre(a, {"AT_FDCWD", R"("/run/mount/utab")", "F_OK"});
  }
  if (call.name == "faccessat2") {
    return ArgumentsAre(a, {"AT_FDCWD", R"("/etc/mtab")", "W_OK", "0"}) ||
           ArgumentsAre(a, {"AT_FDCWD", R"("/run/mount/utab")", "F_OK", "0"});
  }
  if (call.name == "readlink") {
    return IsProperAncestor(PathArgumentAt(a, 0), mountpoint);
  }
  if (call.name == "execve" && a.size() >= 2) {
    std::string quoted = absl::StrCat("\"", mountpoint, "\"");
    std::vector<std::string_view> argv = ArgvOf(a[1]);
    // add_mount: "-o" and the options, which strace may cut, then the
    // spec, also any.
    return a[0] == R"("/bin/mount")" &&
           ArgumentsAre(argv, {R"("/bin/mount")", R"("--no-canonicalize")",
                               R"("-i")", R"("-f")", R"("-t")",
                               R"("fuse.dcfs")", R"("-o")", "*", "*", quoted});
  }
  return false;
}

}  // namespace

std::vector<std::string> WithoutLibfuseMtab(
    const std::vector<std::string> &uses, std::string_view mountpoint) {
  std::vector<std::string> kept;
  for (const std::string &use : uses) {
    std::optional<Call> call = ParseCall(use);
    if (!call.has_value() || !IsLibfuseMtab(*call, mountpoint)) {
      kept.push_back(use);
    }
  }
  return kept;
}

Explained ExplainUses(const std::vector<std::string> &uses,
                      std::span<const KnownFinding> known) {
  Explained explained;
  std::vector<bool> seen(known.size(), false);
  for (const std::string &use : uses) {
    std::optional<Call> call = ParseCall(use);
    if (!call.has_value() || !MarkMatches(*call, known, seen)) {
      explained.unexplained.push_back(use);
    }
  }
  for (size_t k = 0; k < known.size(); ++k) {
    if (!seen[k]) {
      explained.unseen.push_back(
          absl::StrCat(known[k].syscall, " ", known[k].path));
    }
  }
  return explained;
}

}  // namespace dcfs
