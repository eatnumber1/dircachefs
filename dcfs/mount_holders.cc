// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_holders.h"

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

// chosen: the size of one getdents64 call; a listing takes as many calls as
// it needs.
constexpr size_t kListingBytes = 16384;

// The names in the directory `path`.
absl::StatusOr<std::vector<std::string>> NamesIn(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY));
  std::vector<std::string> names;
  std::array<char, kListingBytes> buffer = {};
  for (;;) {
    ASSIGN_OR_RETURN(ssize_t got,
                     BackingGetdents64(dir, buffer.data(), buffer.size()));
    if (got == 0) return names;
    RETURN_IF_ERROR(ForEachDirentName(
        std::span<const char>(buffer).first(static_cast<size_t>(got)),
        [&](std::string_view name) { names.emplace_back(name); }));
  }
}

// Whether a failed read says only that the program ended meanwhile.
bool Vanished(const absl::Status &status) {
  // ESRCH: a read of /proc/PID/maps whose process ended after the open
  // (fs/proc/task_mmu.c:m_start).
  // Pinned: ProcessEndFactsTest.TheMapsOfAReapedProcessReadEsrch
  constexpr std::array<int, 2> kEnded = {ENOENT, ESRCH};
  return absl::c_linear_search(kEnded, StatusToErrno(status));
}

// Whether the path `link` (a magic link of /proc) names a file on the device
// 0:`connection`. Asks the kernel's cache alone: with AT_STATX_DONT_SYNC and
// a mask of 0 a FUSE inode answers with no request to its daemon, so it
// neither waits on a daemon that is stopped nor fails as a dead one's request
// does (ENOTCONN), and nothing is opened. The walk visits every descriptor of
// the machine, and one on an NFS file whose server is away does not hang it
// either: nfs_getattr (fs/nfs/inode.c) goes to out_no_revalidate on
// AT_STATX_DONT_SYNC before it flushes or asks the server (Linux v6.12,
// v6.18 and v7.3-rc7).
// Pinned: NfsFactsTest.AStatxThatNeedNotSyncAsksNothingAndAReadMovesNoAtime
absl::StatusOr<bool> LinkIsOn(std::string_view link, uint32_t connection) {
  ASSIGN_OR_RETURN(
      struct statx stx,
      BackingStatx(DirFd::kCwd, link, AT_STATX_DONT_SYNC | AT_NO_AUTOMOUNT, 0));
  return stx.stx_dev_major == 0 && stx.stx_dev_minor == connection;
}

// Whether some process descriptor of `base`/fd is on 0:`connection`. A
// descriptor that fails (and has not ended) does not stop the walk: a later
// one may be on the connection. If none is, the failure is the walk's: the
// first one.
absl::StatusOr<bool> AnyFdIsOn(std::string_view base, uint32_t connection) {
  ASSIGN_OR_RETURN(std::vector<std::string> fds,
                   NamesIn(absl::StrCat(base, "/fd")));
  absl::Status failed = absl::OkStatus();
  for (const std::string &fd : fds) {
    absl::StatusOr<bool> on =
        LinkIsOn(absl::StrCat(base, "/fd/", fd), connection);
    if (on.ok() && *on) return true;
    // A descriptor closed since the listing is no failure.
    if (!on.ok() && !Vanished(on.status()) && failed.ok()) {
      failed = on.status();
    }
  }
  RETURN_IF_ERROR(failed);
  return false;
}

// Whether some line of the procfs file `path` satisfies `is` for
// `connection`.
absl::StatusOr<bool> AnyLineIs(
    std::string_view path,
    absl::FunctionRef<bool(std::string_view, uint32_t)> is,
    uint32_t connection) {
  ASSIGN_OR_RETURN(std::string text, ReadProcFile(path));
  std::vector<std::string_view> lines = absl::StrSplit(text, '\n');
  return absl::c_any_of(
      lines, [&](std::string_view line) { return is(line, connection); });
}

// Whether the mount table of the program `base` (/proc/PID) lists 0:
// `connection`. A program that has exited and is not yet reaped has no
// namespaces, so the kernel refuses to open its mountinfo with EINVAL
// (fs/proc_namespace.c:mounts_open_common, Linux v6.12, v6.18 and
// v7.3-rc7): it holds nothing, and its end is no failed read.
// Pinned: ProcessEndFactsTest.TheMountinfoOfAZombieIsEinval
absl::StatusOr<bool> MountNamespaceHas(const std::string &base,
                                       uint32_t connection) {
  absl::StatusOr<bool> has =
      AnyLineIs(base + "/mountinfo", MountinfoLineIs, connection);
  if (!has.ok() && StatusToErrno(has.status()) == EINVAL) has = false;
  return has;
}

// One way a program may hold a mount, asked of each connection.
struct Probe {
  Holding holding;
  absl::AnyInvocable<absl::StatusOr<bool>(uint32_t) const> look;
};

std::vector<Probe> ProbesOf(const std::string &base) {
  std::vector<Probe> probes;
  probes.push_back(
      {.holding = Holding::kOpenFile, .look = [base](uint32_t connection) {
         return AnyFdIsOn(base, connection);
       }});
  probes.push_back(
      {.holding = Holding::kMapping, .look = [base](uint32_t connection) {
         return AnyLineIs(base + "/maps", MapsLineIsOn, connection);
       }});
  probes.push_back({.holding = Holding::kWorkingDirectory,
                    .look = [base](uint32_t connection) {
                      return LinkIsOn(base + "/cwd", connection);
                    }});
  probes.push_back(
      {.holding = Holding::kRootDirectory, .look = [base](uint32_t connection) {
         return LinkIsOn(base + "/root", connection);
       }});
  probes.push_back({.holding = Holding::kMountNamespace,
                    .look = [base](uint32_t connection) {
                      return MountNamespaceHas(base, connection);
                    }});
  return probes;
}

// What process `pid` holds of `connections`; `unread` counts the reads that
// failed.
MountHolder Inspect(std::string_view proc_root, pid_t pid,
                    std::span<const uint32_t> connections, size_t &unread) {
  MountHolder holder;
  holder.pid = pid;
  for (const Probe &probe : ProbesOf(absl::StrCat(proc_root, "/", pid))) {
    bool found = false;
    bool failed = false;
    for (uint32_t connection : connections) {
      absl::StatusOr<bool> holds = probe.look(connection);
      if (!holds.ok()) {
        // The next connection may be the one it holds: ask on. A program
        // that ended is no failed read.
        failed = failed || !Vanished(holds.status());
        continue;
      }
      if (*holds) {
        found = true;
        break;
      }
    }
    if (found) {
      holder.holds.push_back(probe.holding);
    } else if (failed) {
      // A hold that was found is no missing program; one that could not be
      // looked for is counted once, whichever connections it failed for.
      ++unread;
    }
  }
  return holder;
}

// What a program holds, by the enumerators of Holding in their order.
constexpr std::array<std::string_view, 5> kPhrases = {
    "an open file", "a mapping", "its working directory", "its root directory",
    "its mount namespace"};
static_assert(static_cast<size_t>(Holding::kMountNamespace) + 1 ==
              kPhrases.size());

std::string Line(const MountHolder &holder) {
  std::vector<std::string_view> phrases;
  phrases.reserve(holder.holds.size());
  for (Holding holding : holder.holds) {
    phrases.push_back(kPhrases[static_cast<size_t>(holding)]);
  }
  // The name is chosen by the program: never raw in a message.
  return absl::StrCat("\n  PID ", holder.pid, " (", EscapeBytes(holder.name),
                      "): ", absl::StrJoin(phrases, ", "));
}

}  // namespace

bool MapsLineIsOn(std::string_view line, uint32_t connection) {
  // "start-end perms offset major:minor inode path"
  std::vector<std::string_view> fields =
      absl::StrSplit(line, ' ', absl::SkipEmpty());
  constexpr size_t kDeviceField = 3;
  if (fields.size() <= kDeviceField) return false;
  std::vector<std::string_view> device =
      absl::StrSplit(fields[kDeviceField], ':');
  uint32_t major = 0;
  uint32_t minor = 0;
  return device.size() == 2 && absl::SimpleHexAtoi(device[0], &major) &&
         absl::SimpleHexAtoi(device[1], &minor) && major == 0 &&
         minor == connection;
}

bool MountinfoLineIs(std::string_view line, uint32_t connection) {
  // "id parent major:minor root mount-point ..."
  std::vector<std::string_view> fields =
      absl::StrSplit(line, ' ', absl::SkipEmpty());
  constexpr size_t kDeviceField = 2;
  return fields.size() > kDeviceField &&
         fields[kDeviceField] == absl::StrCat("0:", connection);
}

absl::StatusOr<HolderSearch> FindMountHolders(
    std::span<const uint32_t> connections, std::string_view proc_root) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, NamesIn(proc_root));
  std::vector<pid_t> pids;
  for (const std::string &name : names) {
    pid_t pid = 0;
    if (absl::SimpleAtoi(name, &pid)) pids.push_back(pid);
  }
  absl::c_sort(pids);
  HolderSearch search;
  for (pid_t pid : pids) {
    MountHolder holder = Inspect(proc_root, pid, connections, search.unread);
    if (holder.holds.empty()) continue;
    // A name that cannot be read is still a program that holds the mount.
    absl::StatusOr<std::string> comm =
        ReadProcFile(absl::StrCat(proc_root, "/", pid, "/comm"));
    holder.name =
        comm.ok() ? std::string(absl::StripAsciiWhitespace(*comm)) : "?";
    search.holders.push_back(std::move(holder));
  }
  return search;
}

std::string DescribeMountHolders(const HolderSearch &search, size_t limit) {
  std::string text = search.holders.empty()
                         ? "No program that keeps it was found in /proc."
                         : "Programs that keep it, as /proc shows:";
  size_t named = std::min(limit, search.holders.size());
  for (const MountHolder &holder :
       std::span<const MountHolder>(search.holders).first(named)) {
    absl::StrAppend(&text, Line(holder));
  }
  if (named < search.holders.size()) {
    absl::StrAppend(&text, "\n  and ", search.holders.size() - named, " more");
  }
  if (search.unread > 0) {
    absl::StrAppend(&text, "\nReads in /proc that failed: ", search.unread,
                    "; a program may be missing.");
  }
  absl::StrAppend(
      &text,
      "\nNot seen by this search: a program in another PID namespace, a mount "
      "namespace kept alive only by a bind mount or an open namespace file, a "
      "file descriptor in flight on a socket, and a working directory that "
      "only one thread of a program has.");
  return text;
}

std::string NameMountHolders(std::span<const uint32_t> connections,
                             std::string_view proc_root) {
  absl::StatusOr<HolderSearch> search =
      FindMountHolders(connections, proc_root);
  if (!search.ok()) {
    return absl::StrCat("Which programs keep it could not be looked up: ",
                        search.status());
  }
  return DescribeMountHolders(*search, kMostHoldersNamed);
}

}  // namespace dcfs
