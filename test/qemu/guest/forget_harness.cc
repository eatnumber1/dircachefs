// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/forget_harness.h"

#include <bits/time.h>
#include <fcntl.h>
#include <linux/stat.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/log.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/context.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dcfs_ioctl_request.h"  // IWYU pragma: keep
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/forget_list.h"
#include "dcfs/testonly/in_process_mount.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"

namespace dcfs {
namespace {

// AT_STATX_FORCE_SYNC: the kernel asks the daemon for the attributes, and does
// not answer from the ones it holds.
constexpr int kForceSync = 0x2000;
constexpr unsigned kStatMask = STATX_BASIC_STATS | STATX_BTIME;
constexpr mode_t kDirMode = 0755;
constexpr mode_t kFileMode = 0644;
constexpr size_t kReadBytes = 16;
constexpr size_t kXattrBytes = 64;
constexpr size_t kListBytes = 256;
constexpr int kNeedsColumn = 2;
constexpr int kSeqColumn = 3;
constexpr mode_t kPermissionBits = 07777;
constexpr double kNanosecondsPerSecond = 1e9;

// A field of the whole statx that the daemon's answer and the source
// directory's do not share, and why. Compared fields are in FullText.
struct Excuse {
  std::string_view field;
  // What dcfs says of the field, and only that is excused: another value, or
  // one before a forget and none after, is a difference.
  std::string_view served;
  std::string_view reason;
};
constexpr std::array<Excuse, 1> kExcused = {{
    {.field = "btime",
     .served = "btime=none",
     .reason = "row F3134: dcfs does not answer FUSE_STATX with the birth "
               "time its cache has, so the kernel reports none; the source "
               "has one. The mend deletes this exception"},
}};

// The names the scenario makes, and the leaves looked up under the held
// directory.
constexpr std::array<std::string_view, 16> kNames = {
    "d",   "d/a",  "d/b", "d/c",  "d/h",    "d/l", "d/e", "d/f",
    "d/g", "d/g2", "x",   "x/g2", "d/none", "d/u", "d/v", "d/w"};
constexpr std::array<std::string_view, 12> kLeaves = {
    "a", "b", "c", "h", "l", "e", "f", "g2", "none", "u", "v", "w"};

// What the harness holds open on each side.
struct Side {
  explicit Side(std::string where, bool is_mount = false)
      : root(std::move(where)), mount(is_mount) {}
  std::string root;
  bool mount;
  FileDescriptor d;  // the directory d
  FileDescriptor a;  // d/a, open for reading
  FileDescriptor c;  // d/c, open for reading, unlinked at step 14
  FileDescriptor g;  // d/g, open for reading, renamed at 17 and 22
  FileDescriptor p;  // d/e, O_PATH, renamed at 13, removed at 19
  FileDescriptor s;  // d/l, a symlink the scenario reads, O_PATH, removed at 24
  FileDescriptor n;  // d/m, a symlink nothing reads, O_PATH, removed at 24
  // On the mount's side: what makes the dirty rows of what the scenario made
  // clean (a periodic sync point that is due, and the change that proves its
  // commit); a plain directory has no dirty rows.
  absl::AnyInvocable<absl::Status()> clean_moment;
};

struct Hold {
  char which = 0;
  std::string rel;
  int flags = 0;
};

struct Step {
  absl::AnyInvocable<absl::Status(Side &) const> op;
  std::optional<Hold> hold;
};

std::string PathOf(const Side &side, std::string_view rel) {
  return absl::StrCat(side.root, "/", rel);
}

// Seconds since the first call, for the log lines of a run: they say where a
// run is and what it costs; nothing decides by them.
double MonotonicSeconds() {
  absl::StatusOr<struct timespec> at = syscalls::clock_gettime(CLOCK_MONOTONIC);
  if (!at.ok()) {
    LogIfFailed(at.status(), "the harness's clock reads zero");
    return 0.0;
  }
  return static_cast<double>(at->tv_sec) +
         (static_cast<double>(at->tv_nsec) / kNanosecondsPerSecond);
}

double Seconds() {
  static double start = MonotonicSeconds();
  return MonotonicSeconds() - start;
}

std::string Find(const absl::btree_map<std::string, std::string> &answers,
                 const std::string &label) {
  auto found = answers.find(label);
  return found == answers.end() ? "<no native answer>" : found->second;
}

std::string ErrText(const absl::Status &status) {
  return status.ok() ? "ok" : absl::StrCat("errno=", StatusToErrno(status));
}

std::vector<uint8_t> BytesOf(std::string_view text) {
  return {text.begin(), text.end()};
}

absl::Status WriteFile(const std::string &path, std::string_view data,
                       int more_flags) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path,
                                 O_WRONLY | O_CREAT | more_flags, kFileMode));
  size_t done = 0;
  while (done < data.size()) {
    std::string_view rest = data.substr(done);
    ASSIGN_OR_RETURN(size_t n, BackingWrite(fd, rest.data(), rest.size()));
    done += n;
  }
  return absl::OkStatus();
}

absl::Status SetXattr(const std::string &path, std::string_view name,
                      std::string_view value) {
  return BackingSetxattr(path, name, BytesOf(value), 0);
}

absl::Status SyncOf(Side &side) {
  ASSIGN_OR_RETURN(FileDescriptor root, BackingOpenat(DirFd::kCwd, side.root,
                                                      O_RDONLY | O_DIRECTORY));
  absl::Status synced = side.mount ? BackingIoctl<kDcfsIocSync>(root).status()
                                   : BackingSyncfs(root);
  RETURN_IF_ERROR(synced);
  if (side.mount) return side.clean_moment();
  // The change that proves the commit, on the mount's side; the same here.
  RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, PathOf(side, "z"), kDirMode));
  return BackingUnlinkat(DirFd::kCwd, PathOf(side, "z"), AT_REMOVEDIR);
}

// The scenario: 24 steps, with the objects held open from some of them.
std::vector<Step> MakeSteps() {
  std::vector<Step> steps;
  auto add = [&](absl::AnyInvocable<absl::Status(Side &) const> op,
                 std::optional<Hold> hold = std::nullopt) {
    steps.push_back(Step{.op = std::move(op), .hold = std::move(hold)});
  };
  add(
      [](Side &s) -> absl::Status {
        return BackingMkdirat(DirFd::kCwd, PathOf(s, "d"), kDirMode);
      },
      Hold{.which = 'd', .rel = "d", .flags = O_RDONLY | O_DIRECTORY});
  add(
      [](Side &s) -> absl::Status {
        return WriteFile(PathOf(s, "d/a"), "hello", O_TRUNC);
      },
      Hold{.which = 'a', .rel = "d/a", .flags = O_RDONLY});
  // d/b, and three objects that nothing holds and nothing removes: a file with
  // an xattr, a symlink and a directory (the rows ForgetInodeRow may take).
  add([](Side &s) -> absl::Status {
    RETURN_IF_ERROR(WriteFile(PathOf(s, "d/b"), "bee", O_TRUNC));
    RETURN_IF_ERROR(WriteFile(PathOf(s, "d/u"), "you", O_TRUNC));
    RETURN_IF_ERROR(SetXattr(PathOf(s, "d/u"), "user.u", "uu"));
    RETURN_IF_ERROR(BackingSymlinkat("u", DirFd::kCwd, PathOf(s, "d/v")));
    return BackingMkdirat(DirFd::kCwd, PathOf(s, "d/w"), kDirMode);
  });
  add([](Side &s) -> absl::Status {
    return SetXattr(PathOf(s, "d/a"), "user.k", "v1");
  });
  add(
      [](Side &s) -> absl::Status {
        return BackingSymlinkat("a", DirFd::kCwd, PathOf(s, "d/l"));
      },
      Hold{.which = 's', .rel = "d/l", .flags = O_PATH | O_NOFOLLOW});
  add([](Side &s) -> absl::Status {
    return BackingLinkat(DirFd::kCwd, PathOf(s, "d/a"), DirFd::kCwd,
                         PathOf(s, "d/h"), 0);
  });
  add([](Side &s) -> absl::Status { return SyncOf(s); });
  add(
      [](Side &s) -> absl::Status {
        return BackingRenameat2(DirFd::kCwd, PathOf(s, "d/b"), DirFd::kCwd,
                                PathOf(s, "d/c"), 0);
      },
      Hold{.which = 'c', .rel = "d/c", .flags = O_RDONLY});
  add(
      [](Side &s) -> absl::Status {
        return BackingMkdirat(DirFd::kCwd, PathOf(s, "d/e"), kDirMode);
      },
      Hold{.which = 'p', .rel = "d/e", .flags = O_PATH | O_DIRECTORY});
  add([](Side &s) -> absl::Status {
    RETURN_IF_ERROR(SetXattr(PathOf(s, "d/c"), "user.k", "cc"));
    return SetXattr(PathOf(s, "d/c"), "user.j", "jj");
  });
  add([](Side &s) -> absl::Status { return SyncOf(s); });
  add([](Side &s) -> absl::Status {
    return WriteFile(PathOf(s, "d/a"), "!", O_APPEND);
  });
  add([](Side &s) -> absl::Status {
    return BackingRenameat2(DirFd::kCwd, PathOf(s, "d/e"), DirFd::kCwd,
                            PathOf(s, "d/f"), 0);
  });
  add([](Side &s) -> absl::Status {
    return BackingUnlinkat(DirFd::kCwd, PathOf(s, "d/c"), 0);
  });
  add([](Side &s) -> absl::Status { return SyncOf(s); });
  add(
      [](Side &s) -> absl::Status {
        return WriteFile(PathOf(s, "d/g"), "gee", O_TRUNC);
      },
      Hold{.which = 'g', .rel = "d/g", .flags = O_RDONLY});
  add([](Side &s) -> absl::Status {
    return BackingRenameat2(DirFd::kCwd, PathOf(s, "d/g"), DirFd::kCwd,
                            PathOf(s, "d/g2"), 0);
  });
  add([](Side &s) -> absl::Status {
    RETURN_IF_ERROR(BackingRemovexattr(PathOf(s, "d/a"), "user.k"));
    return SetXattr(PathOf(s, "d/a"), "user.k2", "v2");
  });
  add([](Side &s) -> absl::Status {
    return BackingUnlinkat(DirFd::kCwd, PathOf(s, "d/f"), AT_REMOVEDIR);
  });
  add([](Side &s) -> absl::Status {
    return BackingUnlinkat(DirFd::kCwd, PathOf(s, "d/a"), 0);
  });
  add([](Side &s) -> absl::Status { return SyncOf(s); });
  add([](Side &s) -> absl::Status {
    RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, PathOf(s, "x"), kDirMode));
    return BackingRenameat2(DirFd::kCwd, PathOf(s, "d/g2"), DirFd::kCwd,
                            PathOf(s, "x/g2"), 0);
  });
  add(
      [](Side &s) -> absl::Status {
        return BackingSymlinkat("b", DirFd::kCwd, PathOf(s, "d/m"));
      },
      Hold{.which = 'n', .rel = "d/m", .flags = O_PATH | O_NOFOLLOW});
  add([](Side &s) -> absl::Status {
    RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, PathOf(s, "d/l"), 0));
    return BackingUnlinkat(DirFd::kCwd, PathOf(s, "d/m"), 0);
  });
  return steps;
}

const std::vector<Step> &Steps() {
  static const absl::NoDestructor<std::vector<Step>> kSteps(MakeSteps());
  return *kSteps;
}

FileDescriptor *absl_nonnull HeldSlot(Side &side, char which) {
  switch (which) {
    case 'd':
      return &side.d;
    case 'a':
      return &side.a;
    case 'c':
      return &side.c;
    case 'g':
      return &side.g;
    case 's':
      return &side.s;
    case 'n':
      return &side.n;
    default:
      return &side.p;
  }
}

absl::Status OpenHold(Side &side, const Hold &hold) {
  ASSIGN_OR_RETURN(
      *HeldSlot(side, hold.which),
      BackingOpenat(DirFd::kCwd, PathOf(side, hold.rel), hold.flags));
  return absl::OkStatus();
}

// The most inodes the kernel holds a lookup of once its caches are dropped: the
// root, and what the held descriptors pin.
size_t ExpectedLookups(int step) {
  size_t held = 1;
  for (int from : {1, 2, 5, 8, 9, 16, 22, 23}) {
    if (step >= from) ++held;
  }
  return held;
}

// Lets go of every descriptor a side holds.
void CloseHolds(Side &side) {
  side.d = FileDescriptor();
  side.a = FileDescriptor();
  side.c = FileDescriptor();
  side.g = FileDescriptor();
  side.p = FileDescriptor();
  side.s = FileDescriptor();
  side.n = FileDescriptor();
}

std::string BasicText(const struct statx &x) {
  return absl::StrFormat("type=%o mode=%o nlink=%u uid=%u gid=%u size=%u",
                         x.stx_mode & S_IFMT, x.stx_mode & kPermissionBits,
                         x.stx_nlink, x.stx_uid, x.stx_gid, x.stx_size);
}

std::string TimeText(const struct statx_timestamp &t) {
  return absl::StrFormat("%d.%09u", t.tv_sec, t.tv_nsec);
}

// Every field of a statx that a file system gives, but its device and mount.
std::string FullText(const struct statx &x) {
  std::string btime = (x.stx_mask & STATX_BTIME) != 0 ? TimeText(x.stx_btime)
                                                      : std::string("none");
  return absl::StrFormat(
      "ino=%u mode=%o nlink=%u uid=%u gid=%u rdev=%u:%u size=%u blocks=%u "
      "blksize=%u atime=%s mtime=%s ctime=%s btime=%s",
      x.stx_ino, x.stx_mode, x.stx_nlink, x.stx_uid, x.stx_gid,
      x.stx_rdev_major, x.stx_rdev_minor, x.stx_size, x.stx_blocks,
      x.stx_blksize, TimeText(x.stx_atime), TimeText(x.stx_mtime),
      TimeText(x.stx_ctime), btime);
}

// A directory's or symlink's atime is kept by dcfs in its cache (a read's
// access time is not written to the backing), so the source is the wrong
// thing to compare it with: Differs leaves it out, and the observation checks
// it against dcfs's own earlier answers instead (AtimeOf, AtimeJudge).
bool IsDirOrLink(std::string_view mode) {
  return absl::StartsWith(mode, "mode=40") ||
         absl::StartsWith(mode, "mode=120");
}

// The atime of a FullText answer, as seconds and nanoseconds.
std::optional<std::pair<int64_t, int64_t>> AtimeOf(const std::string &full) {
  std::vector<std::string_view> tokens = absl::StrSplit(full, ' ');
  for (std::string_view token : tokens) {
    if (!absl::ConsumePrefix(&token, "atime=")) continue;
    std::vector<std::string_view> parts = absl::StrSplit(token, '.');
    int64_t sec = 0;
    int64_t nsec = 0;
    if (parts.size() == 2 && absl::SimpleAtoi(parts[0], &sec) &&
        absl::SimpleAtoi(parts[1], &nsec)) {
      return std::make_pair(sec, nsec);
    }
  }
  return std::nullopt;
}

bool IsDirOrLinkAnswer(const std::string &full) {
  std::vector<std::string_view> tokens = absl::StrSplit(full, ' ');
  return tokens.size() > 1 && IsDirOrLink(tokens[1]);
}

// Whether two FullText answers differ in a field that is not excused; counts
// in `excused`, by field, the fields that differ only as an exception says.
bool Differs(const std::string &want, const std::string &got,
             absl::btree_map<std::string, int> &excused) {
  std::vector<std::string_view> w = absl::StrSplit(want, ' ');
  std::vector<std::string_view> g = absl::StrSplit(got, ' ');
  if (w.size() != g.size()) return true;
  bool differs = false;
  for (size_t i = 0; i < w.size(); ++i) {
    if (w[i] == g[i]) continue;
    std::string key(w[i].substr(0, w[i].find('=')));
    bool excuse = absl::c_any_of(kExcused, [&](const Excuse &e) {
      return e.field == key && e.served == g[i];
    });
    if (key == "atime" && IsDirOrLink(w[1])) continue;
    if (excuse) {
      ++excused[key];
    } else {
      differs = true;
    }
  }
  return differs;
}

struct Seen {
  std::string basic;
  std::string full;
};

Seen SeenOf(const absl::StatusOr<struct statx> &x) {
  if (!x.ok()) {
    return Seen{.basic = ErrText(x.status()), .full = ErrText(x.status())};
  }
  return Seen{.basic = BasicText(*x), .full = FullText(*x)};
}

// The descriptors the harness holds on a side, by label.
std::vector<
    std::pair<std::string_view, std::reference_wrapper<const FileDescriptor>>>
HeldOf(const Side &side) {
  return {{"fd:d", side.d}, {"fd:a", side.a}, {"fd:c", side.c},
          {"fd:g", side.g}, {"fd:p", side.p}, {"fd:s", side.s},
          {"fd:n", side.n}};
}

// What a stat says of every name and held descriptor, by label.
absl::btree_map<std::string, Seen> StatPhase(const Side &side) {
  absl::btree_map<std::string, Seen> seen;
  constexpr int kNoFollow = AT_SYMLINK_NOFOLLOW | kForceSync;
  for (std::string_view name : kNames) {
    seen[std::string(name)] = SeenOf(
        BackingStatx(DirFd::kCwd, PathOf(side, name), kNoFollow, kStatMask));
  }
  for (const auto &[label, held] : HeldOf(side)) {
    const FileDescriptor &fd = held;
    if (!fd.valid()) continue;
    seen[std::string(label)] =
        SeenOf(BackingStatx(fd, "", AT_EMPTY_PATH | kForceSync, kStatMask));
  }
  if (side.d.valid()) {
    for (std::string_view leaf : kLeaves) {
      seen[absl::StrCat("fd:d/", leaf)] =
          SeenOf(BackingStatx(side.d, leaf, kNoFollow, kStatMask));
    }
  }
  return seen;
}

absl::StatusOr<std::vector<std::string>> ListFd(const FileDescriptor &dir) {
  RETURN_IF_ERROR(BackingLseek(dir, 0, SEEK_SET).status());
  std::vector<std::string> names;
  constexpr size_t kBufferBytes = 8192;
  std::vector<char> buf(kBufferBytes);
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n, BackingGetdents64(dir, buf.data(), buf.size()));
    if (n == 0) break;
    RETURN_IF_ERROR(ForEachDirentName(
        std::span<const char>(buf).first(static_cast<size_t>(n)),
        [&](std::string_view name) {
          if (name != "." && name != "..") names.emplace_back(name);
        }));
  }
  absl::c_sort(names);
  return names;
}

std::string Joined(const absl::StatusOr<std::vector<std::string>> &names) {
  if (!names.ok()) return ErrText(names.status());
  return absl::StrJoin(*names, ",");
}

std::string Contents(const absl::StatusOr<std::string> &text) {
  if (!text.ok()) return ErrText(text.status());
  return absl::StrCat("'", *text, "'");
}

absl::StatusOr<std::string> ReadPath(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  return ReadAllFromBacking(fd);
}

// The names of an xattr list buffer, sorted.
std::vector<std::string> XattrNames(std::string_view all) {
  std::vector<std::string> names;
  while (!all.empty()) {
    size_t end = all.find('\0');
    if (end == std::string_view::npos) end = all.size();
    names.emplace_back(all.substr(0, end));
    all.remove_prefix(std::min(all.size(), end + 1));
  }
  absl::c_sort(names);
  return names;
}

// The xattrs of a regular file at `path`: each name and its value.
std::string XattrsOf(const std::string &path) {
  std::vector<char> list(kListBytes);
  absl::StatusOr<size_t> size =
      BackingListxattr(path, list.data(), list.size());
  if (!size.ok()) return ErrText(size.status());
  std::string out;
  for (const std::string &name :
       XattrNames(std::string_view(list.data(), *size))) {
    std::vector<char> value(kXattrBytes);
    absl::StatusOr<size_t> n =
        BackingGetxattr(path, name, value.data(), value.size());
    absl::StrAppend(
        &out, name, "=",
        n.ok() ? std::string(value.data(), *n) : ErrText(n.status()), ";");
  }
  return out;
}

std::string XattrsOfFd(const FileDescriptor &fd) {
  std::vector<char> list(kListBytes);
  absl::StatusOr<size_t> size = BackingFlistxattr(fd, list.data(), list.size());
  if (!size.ok()) return ErrText(size.status());
  std::string out;
  for (const std::string &name :
       XattrNames(std::string_view(list.data(), *size))) {
    std::vector<char> value(kXattrBytes);
    absl::StatusOr<size_t> n =
        BackingFgetxattr(fd, name, value.data(), value.size());
    absl::StrAppend(
        &out, name, "=",
        n.ok() ? std::string(value.data(), *n) : ErrText(n.status()), ";");
  }
  return out;
}

// What reading says of one name: data and xattrs of a file, the listing of a
// directory, the target of a link.
std::string ReadName(const std::string &path) {
  absl::StatusOr<struct statx> x = BackingStatx(
      DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW | kForceSync, kStatMask);
  if (!x.ok()) return absl::StrCat("-", ErrText(x.status()));
  if (S_ISREG(x->stx_mode)) {
    return absl::StrCat("data=", Contents(ReadPath(path)),
                        " xattrs=", XattrsOf(path));
  }
  if (S_ISDIR(x->stx_mode)) {
    return absl::StrCat("list=", Joined(ListDirectory(path)));
  }
  if (!S_ISLNK(x->stx_mode)) return "-";
  std::vector<char> buf(kListBytes);
  absl::StatusOr<size_t> n =
      BackingReadlinkat(DirFd::kCwd, path, buf.data(), buf.size());
  return absl::StrCat(
      "link=", n.ok() ? std::string(buf.data(), *n) : ErrText(n.status()));
}

// What reading says of the files the harness holds open: the first bytes and
// the xattrs.
std::string ReadHeldFile(const FileDescriptor &fd) {
  std::vector<char> buf(kReadBytes);
  absl::StatusOr<size_t> n = BackingPread(fd, buf.data(), buf.size(), 0);
  return absl::StrCat(n.ok()
                          ? absl::StrCat("'", std::string(buf.data(), *n), "'")
                          : ErrText(n.status()),
                      " xattrs=", XattrsOfFd(fd));
}

void AddHeldRead(absl::btree_map<std::string, std::string> &reads,
                 std::string_view label, const FileDescriptor &fd) {
  if (fd.valid()) reads[std::string(label)] = ReadHeldFile(fd);
}

// What reading says of every name and held descriptor: data, listing, link
// target, xattrs.
absl::btree_map<std::string, std::string> ReadPhase(const Side &side) {
  absl::btree_map<std::string, std::string> reads;
  for (std::string_view name : kNames) {
    reads[std::string(name)] = ReadName(PathOf(side, name));
  }
  AddHeldRead(reads, "fd:a", side.a);
  AddHeldRead(reads, "fd:c", side.c);
  AddHeldRead(reads, "fd:g", side.g);
  if (!side.d.valid()) return reads;
  reads["fd:d"] = absl::StrCat("list=", Joined(ListFd(side.d)));
  for (std::string_view leaf : kLeaves) {
    absl::StatusOr<FileDescriptor> fd =
        BackingOpenat(side.d, leaf, O_RDONLY | O_NOFOLLOW);
    reads[absl::StrCat("fd:d/", leaf)] =
        fd.ok() ? Contents(ReadAllFromBacking(*fd)) : ErrText(fd.status());
  }
  return reads;
}

// The native answers of one step, by "stat:label" and "read:label".
absl::btree_map<std::string, std::string> NativeAnswers(
    const Side &side, const absl::Status &op) {
  absl::btree_map<std::string, std::string> answers;
  answers["op"] = ErrText(op);
  for (const auto &[label, seen] : StatPhase(side)) {
    answers[absl::StrCat("stat:", label)] = seen.basic;
    std::optional<std::pair<int64_t, int64_t>> atime = AtimeOf(seen.full);
    if (atime.has_value() && IsDirOrLinkAnswer(seen.full)) {
      answers[absl::StrCat("atimeraw:", label)] =
          absl::StrCat(atime->first, ".", atime->second);
    }
  }
  for (const auto &[label, text] : ReadPhase(side)) {
    answers[absl::StrCat("read:", label)] = text;
  }
  return answers;
}

absl::Status DropCaches() {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, "/proc/sys/vm/drop_caches", O_WRONLY));
  return BackingWrite(fd, "3", 1).status();
}

// --- The rows -------------------------------------------------------------

// How a table's rows are listed and named. `named` tables have a name in the
// key.
struct TableKeys {
  std::string_view table;
  std::string_view list;
  std::string_view match;
  bool named;
};

constexpr std::array<TableKeys, 9> kTableKeys = {{
    {.table = "inodes",
     .list = "SELECT id, x'' FROM inodes ORDER BY id",
     .match = "id = ?1",
     .named = false},
    {.table = "dentries",
     .list = "SELECT parent, name FROM dentries ORDER BY parent, name",
     .match = "parent = ?1 AND name = ?2",
     .named = true},
    {.table = "directories",
     .list = "SELECT inode, x'' FROM directories ORDER BY inode",
     .match = "inode = ?1",
     .named = false},
    {.table = "symlinks",
     .list = "SELECT inode, x'' FROM symlinks ORDER BY inode",
     .match = "inode = ?1",
     .named = false},
    {.table = "xattrs",
     .list = "SELECT inode, name FROM xattrs ORDER BY inode, name",
     .match = "inode = ?1 AND name = ?2",
     .named = true},
    {.table = "held_inodes",
     .list = "SELECT inode, x'' FROM held_inodes ORDER BY inode",
     .match = "inode = ?1",
     .named = false},
    {.table = "subvolumes",
     .list = "SELECT parent, name FROM subvolumes ORDER BY parent, name",
     .match = "parent = ?1 AND name = ?2",
     .named = true},
    {.table = "dirty",
     .list = "SELECT inode, x'' FROM dirty ORDER BY inode",
     .match = "inode = ?1",
     .named = false},
    {.table = "cache_state",
     .list = "SELECT id, x'' FROM cache_state",
     .match = "id = ?1",
     .named = false},
}};

// What goes with an inode row when the row goes: tables whose rows hang from
// it, by the column that names the inode.
struct Cascade {
  std::string_view table;
  std::string_view column;
};

constexpr std::array<Cascade, 6> kInodeCascade = {{
    {.table = "directories", .column = "inode"},
    {.table = "symlinks", .column = "inode"},
    {.table = "xattrs", .column = "inode"},
    {.table = "held_inodes", .column = "inode"},
    {.table = "dentries", .column = "parent"},
    {.table = "subvolumes", .column = "parent"},
}};

const TableKeys *absl_nullable KeysOf(std::string_view table) {
  for (const TableKeys &keys : kTableKeys) {
    if (keys.table == table) return &keys;
  }
  return nullptr;
}

absl::StatusOr<bool> AnyRow(Context &ctx, std::string_view table,
                            const std::string &where, const RowKey &key,
                            bool named) {
  ASSIGN_OR_RETURN(sqlite3::Statement * st,
                   ctx.db.Prepared(absl::StrCat("SELECT 1 FROM \"", table,
                                                "\" WHERE ", where)));
  RETURN_IF_ERROR(st->Bind(1, key.inode));
  if (named) {
    RETURN_IF_ERROR(st->Bind(2, std::span<const uint8_t>(BytesOf(key.name))));
  }
  ASSIGN_OR_RETURN(bool any, st->Step());
  RETURN_IF_ERROR(st->Reset());
  return any;
}

bool Intersects(const std::vector<std::string_view> &a,
                const std::vector<std::string_view> &b) {
  return absl::c_any_of(
      a, [&](std::string_view x) { return absl::c_linear_search(b, x); });
}

// Whether `entry` deletes an inode row, which takes with it the rows that
// hang from it.
bool DeletesInodeRow(const Forgettable &entry) {
  return entry.table == "inodes" && absl::c_linear_search(entry.columns, "id");
}

// Whether the Kept entry `held` holds the row of `key` in its table: its
// predicate holds for the row and its `held`, if set, says true.
absl::StatusOr<bool> HoldsRow(Context &ctx, const Bookkeeping &fs,
                              const Kept &held, const TableKeys &keys,
                              const RowKey &key) {
  ASSIGN_OR_RETURN(bool holds, AnyRow(ctx, held.table,
                                      absl::StrCat("(", keys.match, ") AND (",
                                                   held.predicate, ")"),
                                      key, keys.named));
  if (!holds || !held.held) return holds;
  return held.held(ctx, fs, key);
}

// The Kept entry of `entry`'s own table that holds the row back, if one does.
absl::StatusOr<std::optional<size_t>> HeldByOwnTable(
    Context &ctx, const Bookkeeping &fs, const Forgettable &entry,
    const TableKeys &keys, const RowKey &key, std::span<const Kept> kept) {
  for (size_t i = 0; i < kept.size(); ++i) {
    if (kept[i].table != entry.table ||
        !Intersects(kept[i].columns, entry.columns)) {
      continue;
    }
    ASSIGN_OR_RETURN(bool holds, HoldsRow(ctx, fs, kept[i], keys, key));
    if (holds) return i;
  }
  return std::nullopt;
}

absl::StatusOr<std::vector<RowKey>> ListKeys(Context &ctx,
                                             const TableKeys &keys);

// Whether the Kept entry `held` holds back a row of its table that hangs from
// the inode row of `key` by `column`: with a `held` function, one of those rows
// that it says true for, asked with the key of that row.
absl::StatusOr<bool> HoldsAHangingRow(Context &ctx, const Bookkeeping &fs,
                                      const Kept &held, const Cascade &cascade,
                                      const RowKey &key) {
  if (!held.held) {
    return AnyRow(
        ctx, held.table,
        absl::StrCat(cascade.column, " = ?1 AND (", held.predicate, ")"), key,
        /*named=*/false);
  }
  const TableKeys *absl_nullable keys = KeysOf(held.table);
  if (keys == nullptr) {
    return InternalErrorBuilder()
           << "the Kept entry of " << held.table
           << " has a held function and the harness cannot list the rows of "
              "its table to ask it";
  }
  ASSIGN_OR_RETURN(std::vector<RowKey> rows, ListKeys(ctx, *keys));
  for (const RowKey &row : rows) {
    ASSIGN_OR_RETURN(bool hangs,
                     AnyRow(ctx, held.table,
                            absl::StrCat("(", keys->match, ") AND ",
                                         cascade.column, " = ", key.inode),
                            row, keys->named));
    if (!hangs) continue;
    ASSIGN_OR_RETURN(bool holds, HoldsRow(ctx, fs, held, *keys, row));
    if (holds) return true;
  }
  return false;
}

// The Kept entry of a table whose rows hang from the inode row of `key` that
// holds one of them, if one does.
absl::StatusOr<std::optional<size_t>> HeldByCascade(
    Context &ctx, const Bookkeeping &fs, const RowKey &key,
    std::span<const Kept> kept) {
  for (size_t i = 0; i < kept.size(); ++i) {
    for (const Cascade &c : kInodeCascade) {
      if (kept[i].table != c.table) continue;
      ASSIGN_OR_RETURN(bool holds, HoldsAHangingRow(ctx, fs, kept[i], c, key));
      if (holds) return i;
    }
  }
  return std::nullopt;
}

// The Kept entry that holds back what `entry` does to `key`'s row: one of its
// own table with a column that it forgets, whose predicate holds for the row
// and whose `held`, if set, says true; and, for the function that deletes an
// inode row, a predicate of a table whose rows hang from it.
absl::StatusOr<std::optional<size_t>> HeldBack(
    Context &ctx, const Bookkeeping &fs, const Forgettable &entry,
    const TableKeys &keys, const RowKey &key, std::span<const Kept> kept) {
  ASSIGN_OR_RETURN(std::optional<size_t> own,
                   HeldByOwnTable(ctx, fs, entry, keys, key, kept));
  if (own.has_value() || !DeletesInodeRow(entry)) return own;
  return HeldByCascade(ctx, fs, key, kept);
}

// The keys of every row of the table `keys` names.
absl::StatusOr<std::vector<RowKey>> ListKeys(Context &ctx,
                                             const TableKeys &keys) {
  ASSIGN_OR_RETURN(sqlite3::Statement * list, ctx.db.Prepared(keys.list));
  std::vector<RowKey> found;
  while (true) {
    ASSIGN_OR_RETURN(bool more, list->Step());
    if (!more) break;
    found.push_back(RowKey{.inode = list->Column<int64_t>(0),
                           .name = list->Column<std::string>(1)});
  }
  RETURN_IF_ERROR(list->Reset());
  return found;
}

// The mode of an inode row, or -1 when it has none.
absl::StatusOr<int64_t> ModeOf(Context &ctx, const RowKey &key) {
  ASSIGN_OR_RETURN(sqlite3::Statement * st,
                   ctx.db.Prepared("SELECT COALESCE(mode, -1) FROM inodes "
                                   "WHERE id = ?1"));
  RETURN_IF_ERROR(st->Bind(1, key.inode));
  ASSIGN_OR_RETURN(bool found, st->Step());
  int64_t mode = found ? st->Column<int64_t>(0) : -1;
  RETURN_IF_ERROR(st->Reset());
  return mode;
}

// What the nodeid of each of `rows` is, by a path that leads to it: the first,
// by depth and then by name. One that no name leads to is told by its type and
// size, and by its place among those that have both the same.
absl::Status NameTheObjects(Context &ctx, std::vector<PlannedRow> &rows) {
  std::vector<std::pair<InodeId, std::string>> reached = {{kRootInode, ""}};
  absl::btree_map<InodeId, std::string> objects = {{kRootInode, "/"}};
  ASSIGN_OR_RETURN(
      sqlite3::Statement * names,
      ctx.db.Prepared("SELECT inode, name FROM dentries WHERE parent = ?1 AND "
                      "state = 'present' ORDER BY name"));
  for (size_t next = 0; next < reached.size(); ++next) {
    auto [parent, path] = reached[next];
    RETURN_IF_ERROR(names->Bind(1, parent));
    RETURN_IF_ERROR(
        names->ForEachRow([&](sqlite3::Statement &row) -> absl::Status {
          auto id = row.Column<int64_t>(0);
          std::string child =
              absl::StrCat(path, "/", row.Column<std::string>(1));
          if (objects.emplace(id, child).second)
            reached.emplace_back(id, child);
          return absl::OkStatus();
        }));
  }
  absl::btree_set<InodeId> nameless;
  for (const PlannedRow &row : rows) {
    if (!objects.contains(row.key.inode)) nameless.insert(row.key.inode);
  }
  ASSIGN_OR_RETURN(
      sqlite3::Statement * looks,
      ctx.db.Prepared("SELECT printf('mode %o size %d', mode, size) FROM "
                      "inodes WHERE id = ?1"));
  absl::btree_map<std::string, int> alike;
  absl::btree_set<InodeId> removed;
  for (InodeId id : nameless) {
    RETURN_IF_ERROR(looks->Bind(1, id));
    ASSIGN_OR_RETURN(bool has_row, looks->Step());
    std::string look = has_row ? looks->Column<std::string>(0) : "no row";
    RETURN_IF_ERROR(looks->Reset());
    objects[id] = absl::StrCat("nameless, ", look, " #", ++alike[look]);
    if (!has_row) removed.insert(id);
  }
  for (PlannedRow &row : rows) {
    row.object = objects.at(row.key.inode);
    row.removed = removed.contains(row.key.inode);
  }
  return absl::OkStatus();
}

// Every row of every entry's table, and what holds it back: on the serving
// thread.
absl::Status EnumerateRows(Context &ctx, const Bookkeeping &fs,
                           std::span<const Forgettable> entries,
                           std::span<const Kept> kept, Plan &plan) {
  for (size_t e = 0; e < entries.size(); ++e) {
    const TableKeys *absl_nullable keys = KeysOf(entries[e].table);
    if (keys == nullptr) {
      return InternalErrorBuilder()
             << "the harness cannot list the rows of " << entries[e].table;
    }
    ASSIGN_OR_RETURN(std::vector<RowKey> found, ListKeys(ctx, *keys));
    for (RowKey &key : found) {
      ASSIGN_OR_RETURN(std::optional<size_t> held,
                       HeldBack(ctx, fs, entries[e], *keys, key, kept));
      int64_t mode = -1;
      if (entries[e].table == "inodes") {
        ASSIGN_OR_RETURN(mode, ModeOf(ctx, key));
      }
      plan.rows.push_back(PlannedRow{.entry = e,
                                     .table = std::string(entries[e].table),
                                     .key = std::move(key),
                                     .kept = held,
                                     .mode = mode});
    }
  }
  return NameTheObjects(ctx, plan.rows);
}

// The row of `here`, this run's own rows, that is `planned`, another run's.
// None for a row of a removed object that this run has not: ext4 gives a
// removed file's number to a later file in some runs and not in others, and the
// row is that file's then.
absl::StatusOr<std::optional<RowKey>> KeyInThisRun(const Plan &here,
                                                   const PlannedRow &planned) {
  auto same = [&](const PlannedRow &row) {
    return row.entry == planned.entry && row.object == planned.object &&
           row.key.name == planned.key.name;
  };
  auto found = absl::c_find_if(here.rows, same);
  if (found == here.rows.end() && planned.removed) return std::nullopt;
  RET_CHECK(found != here.rows.end())
      << planned.table << " has no row of " << planned.object << " '"
      << planned.key.name << "' in this run";
  RET_CHECK(found->kept == planned.kept && found->mode == planned.mode)
      << planned.table << "'s row of " << planned.object
      << " is not as it was in the plan";
  return found->key;
}

// The function by what it forgets.
std::string FunctionText(const Forgettable &entry) {
  return absl::StrCat(entry.table, "(", absl::StrJoin(entry.columns, ","), ")");
}

std::string RowText(const PlannedRow &row, const Forgettable &entry) {
  return absl::StrCat(row.table, "[", row.object, ",'", row.key.name, "'] by ",
                      FunctionText(entry));
}

}  // namespace

ForgetHarness::ForgetHarness(std::string work, HarnessOptions options)
    : work_(std::move(work)), options_(std::move(options)) {}

absl::Status ForgetHarness::RecordNative() {
  return RecordNativeAt(0, /*clean=*/false);
}

namespace {

using Answers = absl::btree_map<std::string, std::string>;

// Where a run's native answers are kept: by point and state.
int NativeKey(int point, bool clean) { return (point * 2) + (clean ? 1 : 0); }

// The access times of the directories and symlinks of a source, by name.
using AtimesByName = absl::btree_map<std::string, std::pair<int64_t, int64_t>>;

// The change that proves a periodic sync point's commit, and that the plain
// directory makes too: a directory made and removed.
absl::Status ProveCommit(const Side &side) {
  RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, PathOf(side, "z"), kDirMode));
  return BackingUnlinkat(DirFd::kCwd, PathOf(side, "z"), AT_REMOVEDIR);
}

// Whether the atime of a directory or symlink moved since the answer `before`
// had: the clocks of two runs differ, so a run is compared on that, not on the
// values.
std::string_view MoveWord(const Answers &before, const std::string &key,
                          const std::string &value) {
  auto was = before.find(key);
  if (was == before.end()) return "first";
  return was->second == value ? "same" : "moved";
}

// Whether the atime of a directory or symlink moved since the answer before:
// the clocks of two runs differ, so a run is compared on that. Each native
// change is waited out (WaitOutEveryStamp) before the look after it, as each
// change through the daemon is (Settle): relatime then moves the atime at the
// first look and not again.
void MarkMoves(const Answers &before, Answers &now) {
  Answers moves;
  for (const auto &[key, value] : now) {
    if (!absl::StartsWith(key, "atimeraw:")) continue;
    moves[absl::StrCat("atimemove:", absl::StripPrefix(key, "atimeraw:"))] =
        MoveWord(before, key, value);
  }
  now.merge(moves);
}

// Step `n` of the scenario on the plain directory, and the answers after it.
absl::Status RecordStep(Side &side, int n, Answers &previous,
                        absl::btree_map<int, Answers> &native) {
  const Step &step = Steps()[static_cast<size_t>(n - 1)];
  absl::Status op = step.op(side);
  if (step.hold.has_value()) RETURN_IF_ERROR(OpenHold(side, *step.hold));
  RETURN_IF_ERROR(WaitOutEveryStamp());
  native[n] = NativeAnswers(side, op);
  MarkMoves(previous, native[n]);
  previous = native[n];
  return absl::OkStatus();
}

// The steps up to the point, without a look at anything.
absl::Status ReplayTo(Side &side, int point) {
  for (int n = 1; n <= point; ++n) {
    const Step &step = Steps()[static_cast<size_t>(n - 1)];
    LogIfFailed(step.op(side),
                "a step of the replay failed: the answers after it show it");
    if (step.hold.has_value()) RETURN_IF_ERROR(OpenHold(side, *step.hold));
  }
  return absl::OkStatus();
}

}  // namespace

namespace {

// What a plain directory answers to the same program as a run that forgets at
// `point`: the steps up to the point without a look at anything, the warm-up
// the run does there, then the answers at the point and at every step after.
// `restart`: the program is restarted at the point, and holds nothing after
// it. `wiped` (a restart too): the directories and symlinks have, at the
// point, the access times the source had at the wipe and nothing else of what
// the warm-up did, and what follows is relatime's from there.
absl::Status RecordNativeIn(const std::string &root, int point, bool clean,
                            bool restart,
                            const AtimesByName *absl_nullable wiped,
                            absl::btree_map<int, Answers> &native) {
  RETURN_IF_ERROR(MakeDirectory(root));
  Side side(root);
  RETURN_IF_ERROR(ReplayTo(side, point));
  // The warm-up of a run at its point, then the first answers: what the run
  // saw at the warm-up is what its forget may take back.
  RETURN_IF_ERROR(WaitOutEveryStamp());
  Answers previous = NativeAnswers(side, absl::OkStatus());
  previous = NativeAnswers(side, absl::OkStatus());
  // The clean moment of the run (Session::CleanMoment), whose change is this.
  if (clean) {
    RETURN_IF_ERROR(ProveCommit(side));
    RETURN_IF_ERROR(WaitOutEveryStamp());
  }
  if (restart) CloseHolds(side);
  if (wiped != nullptr) {
    for (const auto &[name, at] : *wiped) {
      std::array<struct timespec, 2> times = {
          {{.tv_sec = at.first, .tv_nsec = at.second},
           {.tv_sec = 0, .tv_nsec = UTIME_OMIT}}};
      RETURN_IF_ERROR(BackingUtimensat(DirFd::kCwd, PathOf(side, name),
                                       times.data(), AT_SYMLINK_NOFOLLOW));
    }
    RETURN_IF_ERROR(WaitOutEveryStamp());
  }
  native[point] = NativeAnswers(side, absl::OkStatus());
  MarkMoves(previous, native[point]);
  previous = native[point];
  for (int n = point + 1; n <= kScenarioSteps; ++n) {
    RETURN_IF_ERROR(RecordStep(side, n, previous, native));
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status ForgetHarness::RecordNativeAt(int point, bool clean) {
  return RecordNativeIn(
      absl::StrCat(work_, "/native", point, clean ? "c" : "d"), point, clean,
      /*restart=*/false, /*wiped=*/nullptr, native_[NativeKey(point, clean)]);
}

namespace {

// A mount, the source it serves, and what the harness holds open on both.
class Session {
 public:
  // The source is in `world`; the mount and the cache too, or in `aside`.
  static absl::StatusOr<std::unique_ptr<Session>> Start(
      const std::string &world, const std::string &aside) {
    RETURN_IF_ERROR(MakeDirectory(world));
    if (!aside.empty()) RETURN_IF_ERROR(MakeDirectory(aside));
    std::string rest = aside.empty() ? world : aside;
    std::string source = absl::StrCat(world, "/src");
    std::string mountpoint = absl::StrCat(rest, "/mnt");
    RETURN_IF_ERROR(MakeDirectory(source));
    RETURN_IF_ERROR(MakeDirectory(mountpoint));
    ASSIGN_OR_RETURN(std::unique_ptr<InProcessMount> mount,
                     InProcessMount::Start(source, mountpoint,
                                           absl::StrCat(rest, "/cache.db")));
    std::unique_ptr<Session> session(
        new Session(world, aside, source, mountpoint, std::move(mount)));
    Session &self = *session;
    session->mounted_.clean_moment = [&self] { return self.CleanMoment(); };
    return session;
  }

  // Step `n` through the mount, and the objects it opens.
  absl::StatusOr<absl::Status> Apply(int n) {
    const Step &step = Steps()[static_cast<size_t>(n - 1)];
    absl::Status op = step.op(mounted_);
    LOG(INFO) << "FORGETLOG t=" << Seconds() << " step " << n
              << " applied: " << ErrText(op);
    if (step.hold.has_value()) {
      mount_->progress().AwaitIdleHolding(held_);
      RETURN_IF_ERROR(OpenHold(mounted_, *step.hold));
      RETURN_IF_ERROR(OpenHold(source_, *step.hold));
      mount_->progress().AwaitQuiet();
      held_ = mount_->progress().Outstanding();
    }
    return op;
  }

  // The periodic sync point that the timer brings, made due by events: the
  // daemon's clock is put an hour (two days, and two more each time: an access
  // time waits a day) ahead, so that every row is old enough, the point begins
  // at the next request and goes on a step after each; the change that proves
  // its commit is a mkdir and rmdir of `z` (the plain directory does the same);
  // the point's clearing follows. No wait and no timer: each is a request, and
  // the daemon idle again. A written file's row and the rows of what has no
  // data wait for this point alone (docs/design.md, "What a sync is").
  absl::Status CleanMoment() {
    constexpr int kHoursPerMoment = 48;
    mount_->progress().AwaitIdleHolding(held_);
    RETURN_IF_ERROR(
        mount_->AdvanceClock(absl::Hours(kHoursPerMoment * ++clean_moments_)));
    mount_->progress().AwaitIdleHolding(held_);
    RETURN_IF_ERROR(ProveCommit(mounted_));
    mount_->progress().AwaitIdleHolding(held_);
    RETURN_IF_ERROR(mount_->RestoreClock());
    mount_->progress().AwaitIdleHolding(held_);
    return absl::OkStatus();
  }

  // What a program that looks at everything would have the cache learn: the
  // answers are not compared.
  absl::btree_map<std::string, Seen> Warm() {
    absl::btree_map<std::string, Seen> stats = StatPhase(mounted_);
    ReadPhase(mounted_);
    return stats;
  }

  // Idle, with the kernel's caches dropped (unless `drop`) and the daemon
  // having seen it forget what it can.
  absl::Status Settle(int n, bool drop) {
    LOG(INFO) << "FORGETLOG t=" << Seconds() << " settle " << n << " holding "
              << held_ << ": " << mount_->progress().Snapshot();
    mount_->progress().AwaitIdleHolding(held_);
    if (drop) {
      RETURN_IF_ERROR(DropCaches());
      // Every FORGET that the drop queued is read (daemon_costs.h,
      // kForgetBarriers): a count of what is left would not say so, a hold
      // whose object is gone leaves one more to come.
      for (int i = 0; i < kForgetBarriers; ++i) {
        RETURN_IF_ERROR(syscalls::statfs(mounted_.root).status());
      }
      mount_->progress().AwaitIdleHolding(held_);
      LOG(INFO) << "FORGETLOG t=" << Seconds()
                << " dropped: " << mount_->progress().Snapshot();
      if (mount_->progress().Lookups() > ExpectedLookups(n)) {
        return InternalErrorBuilder()
               << "the kernel keeps more than " << ExpectedLookups(n)
               << " inodes after its caches were dropped at step " << n << ": "
               << mount_->progress().Snapshot();
      }
    }
    // The native run waits here too (RecordStep). Without it, a change and the
    // look before it can share a tick of the clock, and relatime then moves an
    // access time at another look than native's.
    RETURN_IF_ERROR(WaitOutEveryStamp());
    LOG(INFO) << "FORGETLOG t=" << Seconds() << " settled " << n;
    return absl::OkStatus();
  }

  InProcessMount &mount() { return *mount_; }
  const Side &mounted() const { return mounted_; }
  const Side &source() const { return source_; }

  absl::Status Finish() {
    absl::Status stopped = StopServing();
    RemoveAll(world_);
    if (!aside_.empty()) RemoveAll(aside_);
    return stopped;
  }

  // Lets go of what the harness holds and ends the mount with no stop in order
  // (FinishRun), as a crash does; the source and the cache stay.
  absl::Status StopServing() {
    mounted_ = Side(mounted_.root, /*is_mount=*/true);
    source_ = Side(source_.root);
    mount_->progress().AwaitIdleHolding(0);
    return mount_->Stop();
  }

 private:
  // The mount is made before the session, which holds it from its first
  // moment to its last: Finish stops it and does not let go of it.
  Session(std::string world, std::string aside, const std::string &source,
          const std::string &mountpoint,
          absl_nonnull std::unique_ptr<InProcessMount> mount)
      : world_(std::move(world)),
        aside_(std::move(aside)),
        mount_(std::move(mount)),
        mounted_(mountpoint, /*is_mount=*/true),
        source_(source) {}
  std::string world_;
  std::string aside_;
  // Before the sides, so that it ends after them: the mount's end waits for
  // the files that they hold open on it. Else an error of a run is a hang.
  absl_nonnull std::unique_ptr<InProcessMount> const mount_;
  Side mounted_;
  Side source_;
  uint64_t held_ = 0;
  int clean_moments_ = 0;
};

// The scenario to `point` on a mount, and what a program that looks at
// everything would have the cache learn there: what the last look said, by
// label. In the clean state a clean moment follows; the mount is settled.
absl::StatusOr<absl::btree_map<std::string, Seen>> WarmUp(Session &session,
                                                          int point, bool clean,
                                                          bool drop_caches) {
  for (int n = 1; n <= point; ++n) {
    RETURN_IF_ERROR(session.Apply(n).status());
  }
  RETURN_IF_ERROR(session.Settle(point, /*drop=*/false));
  session.Warm();
  absl::btree_map<std::string, Seen> warmed = session.Warm();
  // What the warm-up read has made dirty (an access time) is cleaned too.
  if (clean) RETURN_IF_ERROR(session.CleanMoment());
  RETURN_IF_ERROR(session.Settle(point, drop_caches));
  return warmed;
}

}  // namespace

std::string ForgetHarness::AsideOf(std::string_view run) const {
  if (options_.aside.empty()) return "";
  return absl::StrCat(options_.aside, "/", run);
}

absl::StatusOr<Plan> ForgetHarness::PlanAt(int point, bool clean) {
  std::string name = absl::StrCat("plan", runs_++);
  ASSIGN_OR_RETURN(
      std::unique_ptr<Session> session,
      Session::Start(absl::StrCat(work_, "/", name), AsideOf(name)));
  RETURN_IF_ERROR(
      WarmUp(*session, point, clean, options_.drop_caches).status());
  Plan plan;
  RETURN_IF_ERROR(session->mount().Between([&](Context &ctx,
                                               const Bookkeeping &fs) {
    return EnumerateRows(ctx, fs, options_.forgettable, options_.kept, plan);
  }));
  RETURN_IF_ERROR(session->Finish());
  return plan;
}

namespace {

using AtimePoint = std::pair<int64_t, int64_t>;

// Judges the atime of each directory and symlink answer: it must move at the
// steps where native's moves, and at no other (the values differ between runs).
class AtimeJudge {
 public:
  // What dcfs answered at the warm-up, before the run's forget.
  void SeeBeforeForget(const absl::btree_map<std::string, Seen> &warmed) {
    for (const auto &[label, seen] : warmed) {
      std::optional<AtimePoint> atime = AtimeOf(seen.full);
      if (atime.has_value() && IsDirOrLinkAnswer(seen.full)) {
        last_.emplace(label, *atime);
      }
    }
  }

  void Observe(int step, const std::string &label, const std::string &got,
               const std::string &native_move, RunReport &report) {
    std::optional<AtimePoint> now = AtimeOf(got);
    if (!IsDirOrLinkAnswer(got) || !now.has_value()) return;
    auto found = last_.find(label);
    if (found == last_.end()) {
      last_.emplace(label, *now);
      return;
    }
    AtimePoint before = found->second;
    found->second = *now;
    if (IgnoresNative(native_move)) return;
    std::string moved = *now == before ? "same" : "moved";
    if (moved == native_move) return;
    report.mismatches.push_back(Mismatch{
        .step = step,
        .label = absl::StrCat("atime:", label),
        .against = "native (moved or not at this step)",
        .expected = absl::StrCat(native_move, ", before ", before.first, ".",
                                 before.second),
        .got = absl::StrCat(moved, ", now ", now->first, ".", now->second)});
  }

 private:
  static bool IgnoresNative(const std::string &native_move) {
    return native_move == "first" || native_move.empty() ||
           native_move.starts_with('<');
  }

  // The last atime dcfs gave, by label.
  absl::btree_map<std::string, AtimePoint> last_;
};

// The first column of every row of `sql`, as text.
absl::StatusOr<std::vector<std::string>> FirstColumn(Context &ctx,
                                                     const std::string &sql) {
  ASSIGN_OR_RETURN(sqlite3::Statement * st, ctx.db.Prepared(sql));
  std::vector<std::string> out;
  while (true) {
    ASSIGN_OR_RETURN(bool more, st->Step());
    if (!more) break;
    out.push_back(st->Column<std::string>(0));
  }
  RETURN_IF_ERROR(st->Reset());
  return out;
}

// Every row of every table, as text: what a forget changed is what differs.
absl::StatusOr<std::string> DatabaseDigest(Context &ctx) {
  ASSIGN_OR_RETURN(
      std::vector<std::string> tables,
      FirstColumn(ctx,
                  "SELECT name FROM sqlite_master WHERE type = 'table' AND "
                  "name NOT LIKE 'sqlite_%' ORDER BY name"));
  std::string digest;
  for (const std::string &table : tables) {
    ASSIGN_OR_RETURN(
        std::vector<std::string> names,
        FirstColumn(ctx, absl::StrCat("SELECT name FROM pragma_table_info('",
                                      table, "')")));
    std::vector<std::string> columns;
    columns.reserve(names.size());
    for (const std::string &name : names) {
      columns.push_back(absl::StrCat("quote(\"", name, "\")"));
    }
    ASSIGN_OR_RETURN(
        std::vector<std::string> lines,
        FirstColumn(
            ctx, absl::StrCat("SELECT ", absl::StrJoin(columns, " || '|' || "),
                              " FROM \"", table, "\"")));
    absl::c_sort(lines);
    absl::StrAppend(&digest, table, ":", absl::StrJoin(lines, "\n"), "\n");
  }
  return digest;
}

// The dirty rows of the dentries named u, v and w, as text.
absl::StatusOr<std::string> DirtyRowsOfTheUnheld(Context &ctx) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * st,
      ctx.db.Prepared(
          "SELECT d.inode, d.reason, d.needs, d.seq FROM dirty d JOIN dentries "
          "e ON e.inode = d.inode WHERE e.name IN (?1, ?2, ?3) ORDER BY "
          "d.inode"));
  int index = 1;
  for (std::string_view name : {"u", "v", "w"}) {
    RETURN_IF_ERROR(st->Bind(index++, std::span<const uint8_t>(BytesOf(name))));
  }
  std::string text;
  while (true) {
    ASSIGN_OR_RETURN(bool more, st->Step());
    if (!more) break;
    absl::StrAppend(&text, "[", st->Column<int64_t>(0), " ",
                    st->Column<std::string>(1),
                    " needs=", st->Column<int64_t>(kNeedsColumn),
                    " seq=", st->Column<int64_t>(kSeqColumn), "] ");
  }
  RETURN_IF_ERROR(st->Reset());
  return text;
}

// The rows of `plan` the selection names and no Kept entry holds back.
std::vector<size_t> ChosenRows(const Plan &plan, const Selection &selection) {
  std::vector<size_t> chosen;
  for (size_t i = 0; i < plan.rows.size(); ++i) {
    const PlannedRow &row = plan.rows[i];
    if (row.kept.has_value()) continue;
    bool pick =
        selection.kind == Selection::Kind::kAll ||
        (selection.kind == Selection::Kind::kRow && selection.row == i) ||
        (selection.kind == Selection::Kind::kRows &&
         absl::c_linear_search(selection.rows, i)) ||
        (selection.kind == Selection::Kind::kTable &&
         selection.table == row.table);
    if (pick) chosen.push_back(i);
  }
  return chosen;
}

// On the serving thread: the forget of the chosen rows, and what it changed.
absl::Status ForgetChosen(Context &ctx, const Bookkeeping &fs,
                          const HarnessOptions &options, const Plan &plan,
                          const std::vector<size_t> &chosen, bool several,
                          RunReport &report) {
  std::span<const Forgettable> entries = options.forgettable;
  Plan here;
  RETURN_IF_ERROR(EnumerateRows(ctx, fs, entries, options.kept, here));
  // All of them before the first is forgotten: that may take a name away.
  std::vector<std::optional<RowKey>> keys;
  for (size_t i : chosen) {
    ASSIGN_OR_RETURN(keys.emplace_back(), KeyInThisRun(here, plan.rows[i]));
  }
  ASSIGN_OR_RETURN(std::string before, DatabaseDigest(ctx));
  for (size_t n = 0; n < chosen.size(); ++n) {
    const PlannedRow &row = plan.rows[chosen[n]];
    const Forgettable &entry = entries[row.entry];
    const std::optional<RowKey> &key = keys[n];
    if (!key.has_value()) {
      absl::StrAppend(&report.forgot, "not in this run: ", RowText(row, entry),
                      "; ");
      continue;
    }
    absl::Status status = entry.forget(ctx, *key);
    ++report.functions_run;
    absl::StrAppend(&report.forgot, RowText(row, entry), "; ");
    // A row an earlier function took with it is gone: no finding in a set.
    if (!status.ok() && !(several && absl::IsNotFound(status))) {
      report.forget_errors.push_back(
          absl::StrCat(RowText(row, entry), ": ", status));
    }
  }
  ASSIGN_OR_RETURN(std::string after, DatabaseDigest(ctx));
  report.changed = after != before;
  return absl::OkStatus();
}

// What a run compares after each step: native's answers, the source's stat,
// and the atimes of directories and symlinks.
class StepObserver {
 public:
  StepObserver(const absl::btree_map<int, Answers> &native, const Side &mounted,
               const Side &source, AtimeJudge &judge, RunReport &report)
      : native_(native),
        mounted_(mounted),
        source_(source),
        judge_(judge),
        report_(report) {}

  void ExpectOp(int step, const absl::Status &op) {
    Expect(step, "op", Find(native_.at(step), "op"), ErrText(op));
  }

  void Observe(int step) {
    const Answers &native = native_.at(step);
    double t0 = Seconds();
    absl::btree_map<std::string, Seen> stats = StatPhase(mounted_);
    double t1 = Seconds();
    absl::btree_map<std::string, Seen> source = StatPhase(source_);
    double t2 = Seconds();
    LOG(INFO) << "FORGETLOG observe " << step << ": stat via mount " << t1 - t0
              << " s, stat of source " << t2 - t1 << " s";
    for (const auto &[label, seen] : stats) {
      ObserveStat(step, label, seen, source[label], native);
    }
    double t3 = Seconds();
    Answers reads = ReadPhase(mounted_);
    LOG(INFO) << "FORGETLOG observe " << step << ": reads via mount "
              << Seconds() - t3 << " s";
    for (const auto &[label, text] : reads) {
      Expect(step, absl::StrCat("read:", label),
             Find(native, absl::StrCat("read:", label)), text);
    }
  }

 private:
  void Expect(int step, const std::string &label, const std::string &want,
              const std::string &got) {
    if (want == got) return;
    report_.mismatches.push_back(Mismatch{.step = step,
                                          .label = label,
                                          .against = "native",
                                          .expected = want,
                                          .got = got});
  }

  void ObserveStat(int step, const std::string &label, const Seen &seen,
                   const Seen &source, const Answers &native) {
    Expect(step, absl::StrCat("stat:", label),
           Find(native, absl::StrCat("stat:", label)), seen.basic);
    judge_.Observe(step, label, seen.full,
                   Find(native, absl::StrCat("atimemove:", label)), report_);
    if (!Differs(source.full, seen.full, report_.excused)) return;
    report_.mismatches.push_back(Mismatch{.step = step,
                                          .label = absl::StrCat("stat:", label),
                                          .against = "source",
                                          .expected = source.full,
                                          .got = seen.full});
  }

  const absl::btree_map<int, Answers> &native_;
  const Side &mounted_;
  const Side &source_;
  AtimeJudge &judge_;
  RunReport &report_;
};

}  // namespace

namespace {

// A real daemon (mount.dcfs as DaemonMount starts it, a checking build that
// writes its counters), the source it serves, and what the harness holds open
// on both. What a restart is made of is here: the daemon stopped, the cache
// deleted or not, the daemon started again. The clean state of a point, which
// needs the daemon's clock (Context), is not part of it.
class DaemonSession {
 public:
  static absl::StatusOr<std::unique_ptr<DaemonSession>> Start(
      const std::string &world) {
    RETURN_IF_ERROR(MakeDirectory(world));
    std::unique_ptr<DaemonSession> session(new DaemonSession(world));
    RETURN_IF_ERROR(MakeDirectory(session->source_.root));
    RETURN_IF_ERROR(MakeDirectory(session->mounted_.root));
    RETURN_IF_ERROR(session->StartDaemon());
    // The clean state of a point needs the daemon's clock, which a real daemon
    // does not give: a sync here is the sync request and the change that
    // proves its commit, and the periodic sync point is not made due.
    DaemonSession &self = *session;
    session->mounted_.clean_moment = [&self] {
      return ProveCommit(self.mounted_);
    };
    return session;
  }

  // Step `n` through the mount, and the objects it opens.
  absl::StatusOr<absl::Status> Apply(int n) {
    const Step &step = Steps()[static_cast<size_t>(n - 1)];
    absl::Status op = step.op(mounted_);
    if (step.hold.has_value()) {
      RETURN_IF_ERROR(OpenHold(mounted_, *step.hold));
      RETURN_IF_ERROR(OpenHold(source_, *step.hold));
    }
    return op;
  }

  // What a program that looks at everything would have the cache learn: the
  // answers are not compared.
  absl::btree_map<std::string, Seen> Warm() {
    absl::btree_map<std::string, Seen> stats = StatPhase(mounted_);
    ReadPhase(mounted_);
    return stats;
  }

  // The daemon has ended every request it was sent (testutil barrier), and
  // after the kernel's caches are dropped (if `drop`) every FORGET they
  // queued: no timer.
  absl::Status Settle(bool drop) {
    if (drop) RETURN_IF_ERROR(DropCaches());
    ASSIGN_OR_RETURN(DaemonCounters daemon, Counters());
    RETURN_IF_ERROR(QueuedForgetsRead(daemon));
    // As in Session::Settle: a look is never in the tick of the change.
    return WaitOutEveryStamp();
  }

  // Stops the daemon: SIGTERM and its exit, or SIGKILL, and the dead mount
  // unmounted. What the scenario holds open is let go first, so that no
  // descriptor is left on the dead mount, and every release of the daemon has
  // ended: the daemon has no work of the scenario's left.
  absl::Status Stop(StopHow how) {
    CloseHolds(mounted_);
    CloseHolds(source_);
    ASSIGN_OR_RETURN(DaemonCounters daemon, Counters());
    RETURN_IF_ERROR(WaitForReleases(daemon));
    if (how == StopHow::kKilled) return mount_->Crash();
    RETURN_IF_ERROR(syscalls::kill(daemon.pid, SIGTERM));
    ASSIGN_OR_RETURN(int wait_status, mount_->Reap());
    if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
      return InternalErrorBuilder() << "the daemon ended with wait status "
                                    << wait_status << ": " << LogOfTheDaemon();
    }
    return RunCommand({"/bin/umount", "-l", mounted_.root});
  }

  absl::Status Meanwhile(WhileStopped what) {
    switch (what) {
      case WhileStopped::kNothing:
        return absl::OkStatus();
      case WhileStopped::kCacheDeleted:
        return WipeCache();
      case WhileStopped::kCleanShutdownForgotten:
        return ForgetTheCleanShutdown();
    }
    return InternalErrorBuilder() << "no such thing to do to a cache";
  }

  // An error if the stop left no mark: there was then nothing to forget, and
  // the run would show nothing.
  absl::Status ForgetTheCleanShutdown() {
    std::string cache_db = absl::StrCat(world_, "/cache.db");
    {
      ASSIGN_OR_RETURN(sqlite3::Connection db,
                       sqlite3::ConnectionFactory{.path = cache_db}.Open());
      ASSIGN_OR_RETURN(
          sqlite3::Statement * mark,
          db.Prepared("SELECT 1 FROM cache_state WHERE clean_shutdown = 1"));
      ASSIGN_OR_RETURN(bool marked, mark->Step());
      RETURN_IF_ERROR(mark->Reset());
      if (!marked) {
        return InternalErrorBuilder()
               << "the stop left no mark of a clean shutdown to forget";
      }
    }
    return ForgetInAStoppedCache(cache_db, ForgetCleanShutdown, RowKey{});
  }

  // The cache directory emptied: the database and what is beside it.
  absl::Status WipeCache() {
    for (std::string_view suffix : {"", "-wal", "-shm", "-recorded"}) {
      absl::Status removed = BackingUnlinkat(
          DirFd::kCwd, absl::StrCat(world_, "/cache.db", suffix), 0);
      if (!removed.ok() && !absl::IsNotFound(removed)) return removed;
    }
    return absl::OkStatus();
  }

  absl::Status StartDaemon() {
    absl::Status removed =
        BackingUnlinkat(DirFd::kCwd, absl::StrCat(world_, "/counters"), 0);
    if (!removed.ok() && !absl::IsNotFound(removed)) return removed;
    RETURN_IF_ERROR(CountInto(absl::StrCat(world_, "/counters")));
    double begun = Seconds();
    ASSIGN_OR_RETURN(
        mount_,
        StartDcfsMount({.source = source_.root,
                        .mountpoint = mounted_.root,
                        .cache_db = absl::StrCat(world_, "/cache.db")}));
    LOG(INFO) << "FORGETLOG the daemon started in " << Seconds() - begun
              << " s";
    return absl::OkStatus();
  }

  const Side &mounted() const { return mounted_; }
  const Side &source() const { return source_; }

  absl::Status Finish() {
    CloseHolds(mounted_);
    CloseHolds(source_);
    ASSIGN_OR_RETURN(DaemonCounters daemon, Counters());
    RETURN_IF_ERROR(WaitForReleases(daemon));
    absl::Status stopped = mount_->Unmount();
    RemoveAll(world_);
    return stopped;
  }

 private:
  explicit DaemonSession(std::string world)
      : world_(std::move(world)),
        mounted_(absl::StrCat(world_, "/mnt"), /*is_mount=*/true),
        source_(absl::StrCat(world_, "/src")) {}

  // What the daemon said, or why that is not known.
  std::string LogOfTheDaemon() const {
    absl::StatusOr<std::string> log = mount_->Log();
    return log.ok() ? *log : absl::StrCat("(no log: ", log.status(), ")");
  }

  absl::StatusOr<DaemonCounters> Counters() const {
    auto running = mount_->Running();
    RETURN_IF_ERROR(running.status());
    return DaemonCounters{.counters = absl::StrCat(world_, "/counters"),
                          .mount = mounted_.root,
                          .pid = *running};
  }

  std::string world_;
  Side mounted_;
  Side source_;
  absl_nullable std::unique_ptr<DaemonMount> mount_;
};

// The access times of the directories and symlinks of the source, by name.
AtimesByName AtimesOfTheSource(const Side &source) {
  AtimesByName atimes;
  for (const auto &[label, seen] : StatPhase(source)) {
    std::optional<AtimePoint> atime = AtimeOf(seen.full);
    if (absl::c_linear_search(kNames, label) && atime.has_value() &&
        IsDirOrLinkAnswer(seen.full)) {
      atimes[label] = *atime;
    }
  }
  return atimes;
}

}  // namespace

absl::Status ForgetInAStoppedCache(const std::string &cache_db,
                                   const ForgetFn &forget, const RowKey &key) {
  ASSIGN_OR_RETURN(sqlite3::Connection db,
                   sqlite3::ConnectionFactory{.path = cache_db}.Open());
  MountFds mounts;
  absl::BitGen rng = SeededBitGen();
  Context ctx{.db = db, .mounts = mounts, .rng = rng};
  return forget(ctx, key);
}

namespace {

std::string_view TextOf(WhileStopped meanwhile) {
  switch (meanwhile) {
    case WhileStopped::kNothing:
      return "the control";
    case WhileStopped::kCacheDeleted:
      return "the cache deleted";
    case WhileStopped::kCleanShutdownForgotten:
      return "cache_state(clean_shutdown) while stopped";
  }
  return "?";
}

}  // namespace

absl::StatusOr<RunReport> ForgetHarness::RunRestartAt(int point, StopHow how,
                                                      WhileStopped meanwhile) {
  bool wipe = meanwhile == WhileStopped::kCacheDeleted;
  ASSIGN_OR_RETURN(std::unique_ptr<DaemonSession> session,
                   DaemonSession::Start(absl::StrCat(work_, "/run", runs_++)));
  RunReport report;
  report.forgot = absl::StrCat(
      TextOf(meanwhile), how == StopHow::kKilled ? ", killed" : ", in order");
  for (int n = 1; n <= point; ++n) {
    RETURN_IF_ERROR(session->Apply(n).status());
  }
  RETURN_IF_ERROR(session->Settle(/*drop=*/false));
  session->Warm();
  absl::btree_map<std::string, Seen> warmed = session->Warm();
  AtimeJudge judge;
  judge.SeeBeforeForget(warmed);
  RETURN_IF_ERROR(session->Stop(how));
  // What native does: the same stop, with the access times the source has at
  // the wipe if the cache is deleted.
  AtimesByName at_the_wipe = AtimesOfTheSource(session->source());
  absl::btree_map<int, Answers> native;
  RETURN_IF_ERROR(RecordNativeIn(absl::StrCat(work_, "/native", runs_++), point,
                                 /*clean=*/false, /*restart=*/true,
                                 wipe ? &at_the_wipe : nullptr, native));
  RETURN_IF_ERROR(session->Meanwhile(meanwhile));
  RETURN_IF_ERROR(session->StartDaemon());
  RETURN_IF_ERROR(session->Settle(options_.drop_caches));
  StepObserver observer(native, session->mounted(), session->source(), judge,
                        report);
  observer.Observe(point);
  for (int n = point + 1; n <= kScenarioSteps; ++n) {
    ASSIGN_OR_RETURN(absl::Status op, session->Apply(n));
    RETURN_IF_ERROR(session->Settle(options_.drop_caches));
    observer.ExpectOp(n, op);
    observer.Observe(n);
  }
  RETURN_IF_ERROR(session->Finish());
  return report;
}

absl::StatusOr<RunReport> ForgetHarness::RunAt(int point, const Plan &plan,
                                               const Selection &selection) {
  int native_key = NativeKey(point, selection.clean);
  if (!native_.contains(native_key)) {
    RETURN_IF_ERROR(RecordNativeAt(point, selection.clean));
  }
  LOG(INFO) << "FORGETLOG t=" << Seconds() << " run " << runs_ << " point "
            << point << " selection " << static_cast<int>(selection.kind)
            << " row " << selection.row << " " << selection.table;
  std::string name = absl::StrCat("run", runs_++);
  ASSIGN_OR_RETURN(
      std::unique_ptr<Session> session,
      Session::Start(absl::StrCat(work_, "/", name), AsideOf(name)));
  RunReport report;
  report.clean = selection.clean;
  ASSIGN_OR_RETURN(
      (absl::btree_map<std::string, Seen> warmed),
      WarmUp(*session, point, selection.clean, options_.drop_caches));
  RETURN_IF_ERROR(
      session->mount().Between([&](Context &ctx, const Bookkeeping &) {
        ASSIGN_OR_RETURN(report.unclean, DirtyRowsOfTheUnheld(ctx));
        return absl::OkStatus();
      }));
  AtimeJudge judge;
  judge.SeeBeforeForget(warmed);
  std::vector<size_t> chosen = ChosenRows(plan, selection);
  if (!chosen.empty()) {
    bool several = selection.kind != Selection::Kind::kRow;
    RETURN_IF_ERROR(
        session->mount().Between([&](Context &ctx, const Bookkeeping &fs) {
          return ForgetChosen(ctx, fs, options_, plan, chosen, several, report);
        }));
    RETURN_IF_ERROR(session->Settle(point, options_.drop_caches));
  }
  StepObserver observer(native_.at(native_key), session->mounted(),
                        session->source(), judge, report);
  LOG(INFO) << "FORGETLOG t=" << Seconds() << " at point " << point
            << ", forgot " << report.functions_run;
  observer.Observe(point);
  for (int n = point + 1; n <= kScenarioSteps; ++n) {
    ASSIGN_OR_RETURN(absl::Status op, session->Apply(n));
    RETURN_IF_ERROR(session->Settle(n, options_.drop_caches));
    observer.ExpectOp(n, op);
    observer.Observe(n);
  }
  RETURN_IF_ERROR(session->Finish());
  LOG(INFO) << "FORGETLOG t=" << Seconds() << " run done, mismatches "
            << report.mismatches.size();
  return report;
}

namespace {

// What the mount and the source answer after a power loss: the stats first,
// which move no access time, then the reads.
void CompareWithSource(int point, const Side &mounted, const Side &source,
                       RunReport &report) {
  auto differ = [&](std::string label, std::string want, std::string got) {
    report.mismatches.push_back(
        Mismatch{.step = point,
                 .label = std::move(label),
                 .against = "the source after the power loss",
                 .expected = std::move(want),
                 .got = std::move(got)});
  };
  absl::btree_map<std::string, Seen> stats = StatPhase(mounted);
  absl::btree_map<std::string, Seen> want = StatPhase(source);
  for (const auto &[label, seen] : stats) {
    if (!Differs(want[label].full, seen.full, report.excused)) continue;
    differ(absl::StrCat("stat:", label), want[label].full, seen.full);
  }
  Answers reads = ReadPhase(mounted);
  Answers from_source = ReadPhase(source);
  for (const auto &[label, text] : reads) {
    if (text == from_source[label]) continue;
    differ(absl::StrCat("read:", label), from_source[label], text);
  }
}

}  // namespace

absl::StatusOr<RunReport> ForgetHarness::RunPowerLossAt(
    int point, const Plan &plan, const Selection &selection, PowerLoss &power) {
  std::string name = absl::StrCat("run", runs_++);
  std::string world = absl::StrCat(work_, "/", name);
  std::string aside = AsideOf(name);
  RET_CHECK(!aside.empty()) << "the cache has to outlive the power loss";
  RunReport report;
  report.clean = selection.clean;
  std::string source;
  std::string mountpoint;
  absl::btree_map<std::string, Seen> before;
  {
    ASSIGN_OR_RETURN(std::unique_ptr<Session> session,
                     Session::Start(world, aside));
    source = session->source().root;
    mountpoint = session->mounted().root;
    RETURN_IF_ERROR(
        WarmUp(*session, point, selection.clean, options_.drop_caches)
            .status());
    std::vector<size_t> chosen = ChosenRows(plan, selection);
    if (!chosen.empty()) {
      bool several = selection.kind != Selection::Kind::kRow;
      RETURN_IF_ERROR(session->mount().Between([&](Context &ctx,
                                                   const Bookkeeping &fs) {
        return ForgetChosen(ctx, fs, options_, plan, chosen, several, report);
      }));
      RETURN_IF_ERROR(session->Settle(point, options_.drop_caches));
    }
    session->Warm();
    RETURN_IF_ERROR(session->Settle(point, /*drop=*/false));
    RETURN_IF_ERROR(power.lose());
    before = StatPhase(Side(source));
    RETURN_IF_ERROR(session->StopServing());
  }
  // The daemon wants a cache that no one else may read, as its own is; the one
  // of a mount in this process is as the umask made it.
  constexpr mode_t kOwnerOnly = 0600;
  for (std::string_view suffix : {"", "-wal", "-shm", "-recorded"}) {
    absl::Status owned = BackingFchmodat(
        DirFd::kCwd, absl::StrCat(aside, "/cache.db", suffix), kOwnerOnly, 0);
    if (!owned.ok() && !absl::IsNotFound(owned)) return owned;
  }
  // Without its mark the daemon would believe no file's row, and none that is
  // wrong would show.
  RETURN_IF_ERROR(
      BackingFstatat(DirFd::kCwd, absl::StrCat(aside, "/cache.db-recorded"))
          .status());
  RETURN_IF_ERROR(power.boot());
  ASSIGN_OR_RETURN(
      std::unique_ptr<DaemonMount> daemon,
      StartDcfsMount({.source = source,
                      .mountpoint = mountpoint,
                      .cache_db = absl::StrCat(aside, "/cache.db")}));
  for (const auto &[label, seen] : StatPhase(Side(source))) {
    if (seen.full != before[label].full) report.lost.push_back(label);
  }
  LOG(INFO) << "FORGETLOG the power loss changed "
            << absl::StrJoin(report.lost, ",");
  RETURN_IF_ERROR(DropCaches());
  {
    Side mounted(mountpoint, /*is_mount=*/true);
    CompareWithSource(point, mounted, Side(source), report);
  }
  ASSIGN_OR_RETURN(std::string log, daemon->Log());
  LOG(INFO) << "FORGETLOG the daemon after the power loss: " << log;
  RETURN_IF_ERROR(daemon->Unmount());
  RemoveAll(world);
  RemoveAll(aside);
  return report;
}

std::string ForgetHarness::Describe(int point, const RunReport &report) {
  std::string excused;
  for (const auto &[field, count] : report.excused) {
    absl::StrAppend(&excused, " ", field, "=", count);
  }
  std::string text = absl::StrCat(
      "forget at point ", point, report.clean ? " clean" : " dirty",
      " (excused answers:", excused,
      "): ", report.forgot.empty() ? "nothing" : report.forgot, "\n");
  for (const std::string &error : report.forget_errors) {
    absl::StrAppend(&text, "  forget failed: ", error, "\n");
  }
  for (const Mismatch &m : report.mismatches) {
    absl::StrAppend(&text, "  after step ", m.step, ", ", m.label, " (against ",
                    m.against, "): expected [", m.expected, "] got [", m.got,
                    "]\n");
  }
  return text;
}

}  // namespace dcfs
